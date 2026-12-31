let dir=URL(fileURLWithPath:a[1])
let out=dir.deletingLastPathComponent()
let share=out.appendingPathComponent("shared.json")
func verify(_ value:Bool,_ note:String){
 guard value else {print("FAIL",note);exit(2)}
 print("PASS",note)
}
func draft(_ id:String)->PrivateSkillDraft {
 request(["op":"skills.drafts.get","id":id],PrivateSkillDraft.self).data!
}
final class MemoryVault {var values=[String:String]()}
func work() throws {
 let catalog=dc_identity_open(a[1])!
 let db=dc_open(a[1])!
 store.handle=NativeStoreReference(raw:db)
 defer {store.handle=nil;dc_identity_close(catalog)}
 precondition(dc_bind_identity(db,"local") != 0)
 let pane=SkillPane(store:store)
 let m=ServerPane(store:store)
 switch a[2] {
 case "scopes":
   pane.reload();drain()
   verify(pane.rows.count==1 && pane.rows[0].enabled,"H09 Swift reads CLI global enable")
   pane.importPath(URL(fileURLWithPath:a[3],isDirectory:true));drain()
   verify(pane.rows.count==2,"H09 local import")
   let project=SkillPane(store:store,scope:"project",scopeID:"p")
   project.reload();drain()
   let one=project.rows.first{$0.package=="one"}!
   project.bind(one,mode:"disable",version:"");drain()
   let chat=SkillPane(store:store,scope:"chat",scopeID:"q")
   chat.reload();drain()
   verify(chat.rows.allSatisfy{!$0.enabled},"H09 project disable inherited by chat")
   chat.bind(one,mode:"enable",version:"1.0.0");drain()
   verify(chat.rows.first{$0.package=="one"}!.origin=="chat","H09 chat overrides project")
   chat.bind(one,mode:"inherit",version:"");drain()
   verify(chat.rows.allSatisfy{!$0.enabled},"H09 restore inheritance")
   project.librarySelection=Set(project.rows.map{$0.id})
   project.applySelection();drain();project.reload();drain()
   verify(project.rows.count==2 && project.rows.allSatisfy{$0.enabled && $0.origin=="project"},"H09 selection")
 case "version":
   pane.reload();drain()
   let row=pane.rows.first{$0.package=="one"}!
   pane.update(row);drain()
   verify(pane.versionReview?.version=="2.0.0" && pane.rows.first{$0.package=="one"}?.version=="1.0.0","H09 update leaves previous pin")
   pane.bind(row,mode:"enable",version:"2.0.0");drain()
   verify(pane.rows.first{$0.package=="one"}?.version=="2.0.0","H09 version switch")
 case "catalog":
   var sources=[CatalogSource]()
   store.catalogRequest(["op":"catalog.list"],as:[CatalogSource].self){sources=$0.data ?? []}
   drain()
   let source=sources.first{$0.id=="owned"}!
   let entry=source.entries.first{$0.packageId=="owned-book"}!
   let file=try String(contentsOfFile:a[3],encoding:.utf8)
   let c=CatalogPane(store:store,source:source,entry:entry,archive:file)
   c.loadDependencyReview("1.0.0");drain()
   verify(c.dependencyReview?.planDigest==a[4],"H10 CLI plan digest matches Swift")
   let bad=CatalogPane(store:store,source:source,entry:entry,archive:file+" ")
   bad.install(source,entry,entry.versions[0],offline:true,destination:nil);drain()
   pane.reload();drain()
   verify(!bad.error.isEmpty && pane.rows.isEmpty,"H10 changed bytes rejected "+bad.error)
   c.install(source,entry,entry.versions[0],offline:true,destination:CatalogDestination(scope:"global",id:"",name:"owned"));drain()
   pane.reload();drain()
   verify(pane.rows.first?.enabled==true && pane.rows.first?.source=="catalog:owned","H10 verified installation + bind "+c.status+c.error)
   c.install();drain()
   verify(c.installed,"H10 plan reuse "+c.status)
 case "draft":
   var current:PrivateSkillDraft?
   store.openSkillDraft(chat:"source",sequence:Int(a[3])!,hash:a[4]){current=$0}
   drain()
   let manager=ManagePane(store:store)
   manager.load();drain()
   verify(manager.items.count==1 && !manager.items[0].approved,"H11 private candidate")
   manager.discard(manager.items[0]);drain()
   verify(manager.items.isEmpty,"H11 discard")
   store.openSkillDraft(chat:"source",sequence:Int(a[3])!,hash:a[4]){current=$0}
   drain()
   let old=current!
   store.configRevision=Int64(a[5])!
   let cancelled=Callbacks()
   cancelled.cancelled=true
   var refusal:WorkspaceReply<SkillDraftFields>?
   store.proposeSkillDraft(old,modelID:"proposer",revision:store.configRevision,cancellation:cancelled){refusal=$0}
   waitFor{refusal != nil}
   verify(refusal?.error=="skill_draft_proposal_cancelled","H11 cancelled proposal")
   var proposal:WorkspaceReply<SkillDraftFields>?
   store.proposeSkillDraft(old,modelID:"proposer",revision:store.configRevision,cancellation:Callbacks()){proposal=$0}
   waitFor{proposal != nil}
   verify(proposal?.data?.title=="Owned suggestion" && draft(old.id).revision==old.revision,"H11 proposal did not edit draft "+(proposal?.error ?? ""))
   var edited:PrivateSkillDraft?
   store.saveSkillDraft(old,fields:proposal!.data!){edited=$0.data};drain()
   verify(edited?.revision==old.revision+1,"H11 explicit save")
   var stale=false
   store.approveSkillDraft(old){stale = !$0.ok};drain()
   verify(stale && !draft(old.id).approved,"H11 stale approval blocked")
   var installed:SkillInstall?
   store.approveSkillDraft(edited!){installed=$0.data};drain()
   verify(installed?.source=="learned:"+old.id,"H11 approved version")
   let published=draft(old.id)
   let editor=SharePane(store:store,draft:published)
   editor.preview();drain()
   editor.save(editor.review!,to:share);drain()
   verify(editor.closed,"H12 exported with reviewed digest")
 case "accept":
   var suggestion:SkillDraftSuggestion?
   store.findSkillDraftSuggestion(chat:"source"){suggestion=$0};drain()
   let s=suggestion!
   verify(s.turnHash==a[3],"H11 CLI and GUI suggestion hashes")
   var accepted:PrivateSkillDraft?
   store.openSkillDraft(chat:s.chat,sequence:s.sequence,hash:s.sourceHash,suggestionTurnHash:s.turnHash){accepted=$0};drain()
   verify(accepted?.approved==false,"H11 accepted suggestion stays private")
 case "uninstall":
   pane.reload();drain()
   let learned=pane.rows.first{$0.source.hasPrefix("learned:")}!
   var ok=false
   store.uninstallLearnedSkill(learned){ok=$0.ok};drain()
   pane.reload();drain()
   verify(ok && pane.rows.isEmpty,"H09 uninstall learned")
 case "recipient":
   pane.previewShared(at:URL(fileURLWithPath:a[3]));drain()
   verify(pane.sharedPackage==nil && !pane.error.isEmpty,"H12 invalid shared file refused")
   pane.previewShared(at:share);drain()
   let pack=pane.sharedPackage!
   verify(pack.digest==a[4] && pack.content.steps.count==2,"H12 CLI and Swift preview agree")
   pane.importShared(pack);drain()
   verify(pane.rows.count==1 && !pane.rows[0].enabled && pane.rows[0].source=="shared:"+pack.digest,"H12 imported disabled")
 case "readLimits", "editLimits", "allowOnly", "rejectLimits":
   m.load();drain()
   let saved=m.settings!
   let row=saved.servers.first{$0.serverName=="custom"}!
   m.edit(row)
   let fields=m.limits
   let original=[fields.timeout,fields.result,fields.message,fields.catalog,fields.exposed]
   verify(original==Array(a[3...7]) && !m.formHasChanges,"H13 cold read "+fields.summary)
   if a[2]=="readLimits" {return}
   if a[2]=="rejectLimits" {
     let invalid=try JSONDecoder().decode([[String]].self,from:Data(contentsOf:URL(fileURLWithPath:a[8])))
     for tuple in invalid {
       m.limits.timeout=tuple[0];m.limits.result=tuple[1];m.limits.message=tuple[2]
       m.limits.catalog=tuple[3];m.limits.exposed=tuple[4]
       precondition(m.formHasChanges && m.limits.values==nil)
       m.add()
       precondition(!m.working && m.settings?.revision==saved.revision)
     }
     let read=request(["op":"mcp.list"],NativeMCPSettings.self).data!
     verify(read.revision==saved.revision && read.servers==saved.servers,"H13 invalid values rejected without writes count=\(invalid.count)")
     return
   }
   if a[2]=="allowOnly" {
     m.allowedTools="local_check"
   } else {
     m.limits.timeout=a[8];m.limits.result=a[9];m.limits.message=a[10]
     m.limits.catalog=a[11];m.limits.exposed=a[12]
   }
   verify(m.formHasChanges && m.limits.values != nil,"H13 valid edit")
   m.add();drain()
   let actual=m.settings!.servers.first{$0.serverName=="custom"}!
   let effective=NativeMCPLimitFields(actual)
   verify(m.settings!.revision==saved.revision+1 && effective==m.limits && m.issue.contains(effective.summary),"H13 saved receipt "+m.issue)
   verify(actual.enabled==row.enabled && actual.url==row.url,"H13 preserved endpoint and activation")
 case "limits":
   m.load();drain()
   let before=m.settings!.servers[0]
   m.edit(before)
   verify(m.allowedTools==(before.allowedTools ?? []).joined(separator:"\n"),"H13 allowlist unchanged")
   m.limits.timeout="13000"
   m.add();drain()
   let after=m.settings!.servers[0]
   print("H13 timeout only",before.toolCallTimeoutMs!,after.toolCallTimeoutMs!,"message",before.messageBytes!,after.messageBytes!,"catalog",before.catalogBytes!,after.catalogBytes!,"exposed",before.exposedBytes!,after.exposedBytes!,m.issue)
   verify(after.toolCallTimeoutMs==13000,"H13 timeout saved")
 case "server":
   m.load();drain()
   verify(m.settings?.revision==1,"H13 initial settings")
   m.command=a[3];m.cwd=out.path;m.arguments="--local";m.limits.timeout="1200";m.limits.result="32768"
   m.add();drain()
   verify(m.settings?.revision==2 && m.settings?.servers.first?.enabled==false,"H13 registered disabled "+m.issue)
   m.probe();drain()
   verify(m.tools.isEmpty,"H14 disabled empty")
 case "probe":
   m.load();drain()
   verify(m.settings!.servers[0].enabled,"H13 Swift reads CLI enable")
   m.probe();waitFor{!m.working}
   print("MCP",m.probeIssue,m.tools.map{$0.alias})
   if a[3]=="ok" {verify(m.tools.map{$0.alias}==["mcp__owned__local_check"],"H14 selected tool only")}
   else {verify(m.tools.isEmpty && m.probeIssue.contains(a[3]),"H14 refusal "+a[3])}
 case "remove":
   m.load();drain()
   let stale=m.settings!
   m.change(stale.servers[0],remove:false);drain()
   let fresh=m.settings!
   m.settings=stale;m.save([]);drain()
   verify(m.issue.contains("未保存"),"H13 revision conflict")
   m.load();drain()
   verify(m.settings==nil ? false : m.settings!.revision==fresh.revision && m.settings!.servers.first?.enabled==false,"H13 disabled persisted")
   m.change(m.settings!.servers[0],remove:true);drain()
   verify(m.settings!.servers.isEmpty,"H13 removal")
 case "vault":
   let memory=MemoryVault()
   var vault=dc_mcp_vault(user:Unmanaged.passUnretained(memory).toOpaque(),load:nil,save:{ctx,who,key,value in
     guard let ctx,let who,let key else{return 0}
     let v=Unmanaged<MemoryVault>.fromOpaque(ctx).takeUnretainedValue()
     v.values[String(cString:who)+String(cString:key)]=value.map{String(cString:$0)}
     return 1
   })
   dc_mcp_set_vault(db,&vault)
   defer {dc_mcp_set_vault(db,nil)}
   m.load();drain()
   let server=m.settings!.servers[0]
   m.credential="q23-owned-value";m.writeCredential(server,remove:false);drain()
   verify(memory.values.count==1 && memory.values.values.first=="q23-owned-value","H13 injected vault save "+m.issue)
   m.writeCredential(server,remove:true);drain()
   verify(memory.values.isEmpty,"H13 injected vault clear")
 default: fatalError()
 }
}
try work()
