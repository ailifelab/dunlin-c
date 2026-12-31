import SwiftUI
import CDesktop

func verify(_ ok:Bool, _ name:String) {
  print(ok ? "PASS" : "FAIL",name)
  if !ok {exit(1)}
}
@MainActor func waitDone(_ active:()->Bool) async {
  for _ in 0..<600 {
    if !active() { return }
    try! await Task.sleep(nanoseconds:20_000_000)
  }
  print("FAIL 超时")
  exit(1)
}
@MainActor func change(_ name:String, _ expected:Bool = true, _ action: (@escaping(Bool,String)->Void)->Void) async {
  let result:(Bool,String) = await withCheckedContinuation { c in action { c.resume(returning: ($0,$1)) } }
  verify(result.0 == expected,"\(name) ok=\(result.0) \(result.1)")
}
@main struct Check {
  @MainActor static func main() async throws {
    setbuf(stdout,nil)
    NSApplication.shared.setActivationPolicy(.prohibited)
    let args=CommandLine.arguments
    let root=URL(fileURLWithPath:args[1])
    let owner=dc_identity_open(root.path)!
    if args[2]=="legacy" {
      defer { dc_identity_close(owner) }
      let dir=URL(fileURLWithPath:args[3])
      let f=dir.appendingPathComponent("settings.json")
      let s=WorkspaceStore(dir,args[4])
      defer {dc_close(s.handle!.raw)}
      let before=try Data(contentsOf:f)
      for select in [false,true] {
        s.generalPreferences.defaultPermissionMode="request"
        s.error=""
        if select {s.legacySelect()} else {s.legacyRestore()}
        let actual=s.generalPreferences.defaultPermissionMode
        print("E03",args[4],select ? "IdentityStore" : "restore",actual,s.profileID,s.defaultProfileID,s.error)
        if args[5]=="invalid" {
          verify(!s.error.isEmpty,"E03 损坏提示")
        } else {
          verify(s.error.isEmpty && actual==args[5] && s.defaultProfileID==args[6] && s.theme=="system" && !s.showReasoning,"E03 旧权限与默认模型")
        }
      }
      verify(try Data(contentsOf:f)==before,"E03 读取不改写")
      s.error=""
      s.saveSettings()
      verify((args[5]=="invalid") == !s.error.isEmpty,"E03 保存结果 "+s.error)
      return
    }
    let s=WorkspaceStore(root)
    defer { dc_close(s.handle!.raw); dc_identity_close(owner) }
    func model(_ id:String)->ModelProfile { s.profiles.first{$0.id == id}! }
    func saved()->ConfigRegistry { s.loadConfiguration(s.handle!)! }
    func configView() {
      s.draw(ProviderConfigurationView(reveal:.constant(nil),focus:.constant(nil),requestedCatalog:.constant(nil),
        preferredProvider:nil,edit:{_,_,_ in fatalError()},providerSaved:{_ in fatalError()}),"ProviderConfigurationView")
    }
    print("GO",args[2],s.configRevision,s.providers.count,s.profiles.count)
    switch args[2] {
    case "edit":
      configView()
      verify(model("solo").providerID == "" && model("m0").credentialRevision == 7 && model("m0").systemPrompt != nil,"E01 独立模型与私有字段在原生编辑域可用")
      let provider = s.providers.first{$0.id == "localapi"}!
      var item = ProviderProfile(id:"scratch",name:"临时",endpoint:provider.endpoint,authentication:"none",routeID:"scratch-route")
      await change("E02 新建") { s.saveProviderConnection(item,completion:$0) }
      item.name = "已编辑"
      await change("E02 改名") { s.saveProviderConnection(item,completion:$0) }
      var conflict=item; conflict.routeID="alias"
      let old=saved()
      await change("E02 路由冲突",false) { s.saveProviderConnection(conflict,completion:$0) }
      verify(saved().revision==old.revision && saved().providers==old.providers,"E02 拒绝不改配置")
      let cb=Callbacks()
      let route=provider.applying(to:ModelProfile())
      cb.cancel()
      verify(fetchNativeModelInventory(profile:route,directory:root,secret:nil,cancellation:cb)==nil,"E04 取消不发请求")
      let inventory=fetchNativeModelInventory(profile:route,directory:root,secret:nil,cancellation:Callbacks())!
      let rows=inventory.uniqueModels
      verify(inventory.ok && rows.count==19,"E04 回环目录两页去重")
      let selection=Set(rows.map{SettingsModelCatalog.ModelKey(model:$0.id)})
      await change("E02 目录选择批量保存") { s.saveProviderModels(provider,choices:rows,selected:selection,completion:$0) }
      let list=saved().models
      let last=ModelListPage(list,page:Int.max)
      let matches=ModelListPage.matches(list,providers:s.providers,query:"remote18")
      verify(last.page==2 && last.items.count==6 && matches.count==1 && last.items.last?.id==matches.first?.id,"E01 22 项末页 6 项，搜索命中末页")
      let ids=Set(list.filter{$0.providerID==provider.id}.map(\.id))
      s.draw(ModelBatchEditor(provider:provider,selected:ids,onSaved:{_ in fatalError()}),"ModelBatchEditor")
      let patch=ModelParameterPatch(maxOutput:256)
      let changed=try list.map{ids.contains($0.id) ? try patch.applying(to:$0) : $0}
      await change("E02 参数补丁") { s.saveConfiguration(models:changed,providers:s.providers,completion:$0) }
      let current=saved()
      var bad=s.profiles
      bad[0].name="unexpected";bad[1].id=bad[0].id
      await change("E02 混合有效与重复 ID",false) { s.saveConfiguration(models:bad,providers:s.providers,completion:$0) }
      verify(saved().models==current.models && saved().revision==current.revision,"E02 原子回滚")
      s.configRevision -= 1
      await change("E02 旧修订",false) { s.saveConfiguration(models:s.profiles,providers:s.providers,completion:$0) }
      s.acceptConfiguration(saved())
      s.confirmFixtureRemoval=true
      s.runningModelIDs=["m0"]
      await change("E02 活动引用禁止删除",false) { s.deleteConfiguration(model:model("m0"),completion:$0) }
      s.runningModelIDs=[]
      await change("E02 删除临时服务商") { s.deleteConfiguration(provider:item,completion:$0) }
      verify(!saved().providers.contains(item) && model("m0").credentialRevision==7,"E02 删除读回，未选中凭据不变")
      configView()
    case "probe":
      let raw=model("solo")
      verify(raw.deploymentLimit==32768 && raw.outputLimit==2048 && raw.contextBudget==16384,"E02 Swift 读回 CLI 独立模型配置")
      verify(raw.capabilitiesRecord == nil,"E01 已填上限不视为服务观测")
      let rows=fetchNativeModelInventory(profile:raw,directory:root,secret:nil,cancellation:Callbacks())
      verify(rows?.ok==true && rows?.uniqueModels.first?.id==raw.model,"E04 独立模型枚举")
      s.testConnection(profile:raw.id)
      await waitDone {s.checkingConnection}
      print(s.connectionStatus)
      let observed=model("solo")
      verify(observed.capabilitiesRecord?.source.kind=="service_reported" && observed.contextLimit==65536,"E04 保存服务观测")
      let review=ModelDeploymentReview(epoch:s.identityEpoch,revision:s.configRevision,profile:observed)
      s.draw(DeploymentConfirmationView(review:review,issue:nil,working:false,cancel:{},confirm:{}),"DeploymentConfirmationView")
      verify(saved().revision==review.revision && observed.confirmedDeploymentRecord==nil,"E04 仅审核不提交")
      await change("E04 显式确认") { s.confirmModelDeployment(review,completion:$0) }
      await change("E04 旧确认拒绝",false) { s.confirmModelDeployment(review,completion:$0) }
      verify(model("solo").confirmedDeploymentRecord != nil && saved().models==s.profiles,"E04 部署与观测独立落盘")
    case "outage":
      let old=saved()
      s.testConnection(profile:"solo")
      await waitDone {s.checkingConnection}
      verify(s.connectionStatus.contains("503") && saved().models==old.models && saved().revision==old.revision,"E04 "+s.connectionStatus)
    case "rotate":
      verify(model("solo").confirmedDeploymentRecord != nil,"E04 重开确认有效")
      var models=s.profiles
      let index=models.firstIndex{$0.id=="solo"}!
      models[index].credentialRevision=8
      models[index].credentialID="generation-eight"
      models[index].authentication="bearer"
      await change("E04 同名更换凭据") { s.saveConfiguration(models:models,providers:s.providers,completion:$0) }
      verify(model("solo").confirmedDeploymentRecord==nil && model("solo").capabilitiesRecord==nil,"E04 旧确认与服务观测均已失效")
      let replacement=model("solo")
      var update=s.profiles
      update[index].deploymentLimit=32768;update[index].outputLimit=2048
      await change("E04 保存新代次声明"){s.saveConfiguration(models:update,providers:s.providers,completion:$0)}
      let newer=ModelDeploymentReview(epoch:s.identityEpoch,revision:s.configRevision,profile:model("solo"))
      await change("E04 仅审核新声明，不读取任何凭据"){s.confirmModelDeployment(newer,completion:$0)}
      verify(model("solo").confirmedDeploymentRecord != nil,"E04 同名新凭据声明有效")
      update=s.profiles
      update[index].credentialRevision=9
      await change("E04 仅凭据代次 8→9"){s.saveConfiguration(models:update,providers:s.providers,completion:$0)}
      verify(model("solo").keychainID==replacement.keychainID && model("solo").confirmedDeploymentRecord==nil,"E04 同凭据引用且同协议旧确认失效")
    case "switch":
      let source=try String(contentsOfFile:"import.yaml",encoding:.utf8)
      let old=saved()
      s.previewConfiguration("!!js invalid")
      verify(s.configImportPlan==nil && !s.configImportIssue.isEmpty && saved().revision==old.revision,"E03 非静态源拒绝")
      s.previewConfiguration(source)
      guard let plan=s.configImportPlan else {print("FAIL import",s.configImportIssue);exit(1)}
      verify(plan.providers.first?.routeID?.hasPrefix("alias-imported-")==true && saved().revision==old.revision,"E03 同路由预览改名且未应用")
      s.applyConfiguration(plan){verify($0==nil,"E03 导入应用")}
      s.applyConfiguration(plan){verify($0 != nil,"E03 计划不可重放")}
      let after=saved()
      verify(after.revision==old.revision+1 && after.models.count==old.models.count+2,"E03 仅增加两条")
      s.defaultProfileID="m0";s.profileID="m0";s.saveSettings()
      s.selected="long"
      s.chats=s.decode(dc_chats(s.handle!.raw),as:[Chat].self)!
      s.previewModelSwitch(to:"small")
      await waitDone {s.switchingModel}
      guard let review=s.modelSwitchPlan else {print("FAIL",s.error);exit(1)}
      s.draw(ModelSwitchView(review:review),"ModelSwitchView")
      print("E03 swift preview",review.contextFit,review.canSwitch,review.historyEstimateTokens ?? -1,review.inputBudget ?? -1)
      verify(review.contextFit=="requires_compaction" && review.canSwitch,"E03 可压缩历史允许切换")
      var caps=dc_context_capabilities()
      caps.deployment_limit=1024
      caps.client_limit=4194304
      caps.output_limit=65536
      caps.requested_output=128
      caps.overhead_reserve=128
      verify(ModelContextBudget.preview(caps,choice:1024,protectedInput:767) != nil &&
             ModelContextBudget.preview(caps,choice:1024,protectedInput:768) == nil &&
             ModelContextBudget.preview(caps,choice:1024,protectedInput:1142) == nil,
             "E03 保护输入 767 可容纳，768 已无余量，1142 超限拒绝")
      if await s.pressCancel(review) {
        try await Task.sleep(nanoseconds:150_000_000)
        verify(s.modelSwitchPlan==nil,"E03 离屏实际取消动作")
      } else { s.cancelModelSwitch() }
      s.workspaceRequest(["op":"chats.metadata","id":"long"],as:ChatMetadata.self){verify($0.data?.model=="m0","E03 取消保留原模型")}
      s.previewModelSwitch(to:"small")
      await waitDone {s.switchingModel}
      if let next=s.modelSwitchPlan {s.applyModelSwitch(next)}
      await waitDone {s.switchingModel}
      s.workspaceRequest(["op":"chats.metadata","id":"long"],as:ChatMetadata.self){verify($0.data?.model=="small","E03 可压缩切换落盘");print("E03 swift applied model",$0.data?.model ?? "nil",s.modelSwitchError)}
      s.cancelModelSwitch()
      s.previewModelSwitch(to:"m1")
      await waitDone {s.switchingModel}
      guard let normal=s.modelSwitchPlan else {print("FAIL",s.error);exit(1)}
      s.applyModelSwitch(normal)
      await waitDone {s.switchingModel}
      verify(s.profileID=="m1" && s.defaultProfileID=="m0" && s.modelSwitchError.isEmpty,"E03 切换与新聊默认值独立")
    case "tools":
      s.chats=s.decode(dc_chats(s.handle!.raw),as:[Chat].self)!
      s.selected="chat";s.profileID="m0"
      s.workspaceRequest(["op":"chats.metadata","id":"chat"],as:ChatMetadata.self){s.draft=$0.data!.draft}
      let key=s.chatBudgetPreviewKey(edited:model("m0"),unsavedCredential:false)
      let result:WorkspaceReply<ChatBudgetPreview> = await withCheckedContinuation { c in
        s.previewChatBudget(key){ reply,_ in c.resume(returning:reply) }
      }
      guard let view=result.data, view.hasMeasurement else {print("FAIL E05 tools",result.error ?? "",result.data?.reason ?? "");exit(1)}
      let expected=try JSONSerialization.jsonObject(with:Data(contentsOf:URL(fileURLWithPath:"tools.json"))) as! [String:Any]
      print("E05 with tools",view.toolCount!,view.protectedInput!,view.fullInput!,view.canFit!)
      verify(view.toolCount!>0 && view.toolCount==expected["toolCount"] as? Int &&
        view.protectedInput==expected["protectedInput"] as? UInt64 && view.fullInput==expected["fullInput"] as? UInt64 &&
        view.canFit==expected["canFit"] as? Bool,"E05 有工具同草稿")
      s.attachmentBusy=true
      verify(s.chatBudgetPreviewKey(edited:model("m0"),unsavedCredential:false).unavailableReason != nil,"E05 待处理附件不得估算")
    case "quote":
      let allowed=model("saved")
      for port in ["",":443"] {
        for suffix in ["","/"] {
          let route=ReferencePriceRoute(endpoint:"https://api.deepseek.com"+port+"/anthropic"+suffix,
            model:allowed.model,protocolName:allowed.protocolName,authentication:allowed.authentication)
          let quote=try PublicModelPricing.observation(data:Data(contentsOf:URL(fileURLWithPath:"price.json")),route:route)
          verify(route.supportsRefresh && quote.inputRate=="0.15","E06 合法入口 "+route.endpoint)
        }
      }
      for endpoint in ["https://api.deepseek.com:444/anthropic","https://api.deepseek.com/anthropic?x",
                       "https://api.deepseek.com/anthropic#x","https://api.deepseek.com/anthropic/more",
                       "http://api.deepseek.com/anthropic","https://other.invalid/anthropic"] {
        let route=ReferencePriceRoute(endpoint:endpoint,model:allowed.model,protocolName:allowed.protocolName,
          authentication:allowed.authentication)
        do { _ = try await PublicModelPricing.fetch(route:route); verify(false,"错误线路") }
        catch ReferencePricingError.unsupportedRoute {}
      }
      let cancelled=PriceEditor(s,allowed)
      cancelled.start()
      cancelled.referencePriceTask?.cancel()
      await waitDone {cancelled.referencePriceLoading}
      verify(PricePeer.count==0 && cancelled.referencePrice==nil,"E06 非法入口与取消均未进入传输")

      for id in ["wrong","unknown"] {
        let ed=PriceEditor(s,model(id)), prior=PricePeer.count
        ed.start()
        await waitDone {ed.referencePriceLoading}
        print("E06 unsupported",id,"GET",PricePeer.count-prior,ed.referencePriceIssue)
        verify(ed.referencePrice==nil && !ed.referencePriceIssue.isEmpty,"E06 不可用价格未入库 "+id)
        if PricePeer.count>prior {print("FAIL E06 unsupported reached transport",id)}
      }
      let ed=PriceEditor(s,model("saved"))
      let initial=PricePeer.count
      ed.start()
      await waitDone {ed.referencePriceLoading}
      print("E06 refresh",ed.referencePriceIssue)
      guard let quote=ed.referencePrice else {exit(1)}
      verify(quote.inputRate=="0.15" && quote.validUntil-quote.observedAt==21600 && PricePeer.count==initial+1,"E06 明确读取报价与 SDK 六小时时间戳")
      PricePeer.offline=true
      ed.start()
      await waitDone {ed.referencePriceLoading}
      verify(ed.referencePrice?.id==quote.id && !ed.referencePriceIssue.isEmpty && PricePeer.count==initial+2,"E06 断网保留旧记录")
      let fresh:ModelReferencePrice? = await withCheckedContinuation { c in s.readReferencePrice(model:"saved",revision:s.configRevision) { c.resume(returning:$0) } }
      verify(fresh==quote && saved().revision==2,"E06 回读报价不修改配置修订")
      print("E06 SHA",quote.sourceHash)
    case "stale":
      let old=PriceEditor(s,model("saved"))
      let prior=s.configRevision
      var rows=s.profiles; rows[1].name="修订变化"
      let body:[String:Any]=["op":"config.save","revision":prior,"models":try JSONSerialization.jsonObject(with:JSONEncoder().encode(rows)),
        "providers":try JSONSerialization.jsonObject(with:JSONEncoder().encode(s.providers))]
      s.workspaceRequest(body,as:ConfigRegistry.self) {verify($0.ok && $0.data?.revision==prior+1,"E06 模拟提交后窗口尚未接收新修订")}
      old.start()
      await waitDone {old.referencePriceLoading}
      print("E06 stale GET",PricePeer.count,old.referencePriceIssue)
      verify(old.referencePrice==nil && saved().revision==prior+1,"E06 旧修订无报价写入")
      if PricePeer.count>0 {print("FAIL E06 stale reached transport")}
    case "expired":
      let q:ModelReferencePrice? = await withCheckedContinuation { c in s.readReferencePrice(model:"saved",revision:s.configRevision) { c.resume(returning:$0) } }
      verify(q==nil && PricePeer.count==0,"E06 过期不展示不联网")
    case "advice":
      let draft=model("saved")
      s.chats=s.decode(dc_chats(s.handle!.raw),as:[Chat].self)!
      s.projects=[ProjectRecord(id:"proj",policy:"noTools")]
      s.selected="topic";s.profileID=draft.id
      s.workspaceRequest(["op":"chats.metadata","id":"topic"],as:ChatMetadata.self){s.draft=$0.data!.draft}
      let key=s.chatBudgetPreviewKey(edited:draft,unsavedCredential:false)
      let fresh:ModelReferencePrice? = await withCheckedContinuation { c in s.readReferencePrice(model:"saved",revision:s.configRevision) { c.resume(returning:$0) } }
      guard let price=fresh else {print("FAIL E05 missing fresh price");exit(1)}
      let result:(WorkspaceReply<ChatBudgetPreview>,String?) = await withCheckedContinuation { c in
        s.previewChatBudget(key,referencePrice:price.id,referencePlanningInput:12000){ c.resume(returning:($0,$1)) }
      }
      guard let view=result.0.data,view.hasMeasurement, let raw=result.1,let advice=view.referenceAdvice,advice.usable,
        let selected=advice.selectedWindow,let fp=advice.fingerprint else {
        print("FAIL E05",result.0.error ?? "",result.0.data?.reason ?? "",result.0.data?.referenceAdvice?.reasonDescription ?? "");exit(1)
      }
      let expected=try JSONSerialization.jsonObject(with:Data(contentsOf:URL(fileURLWithPath:"expected.json"))) as! [String:Any]
      let actual:[String:Any]=["protectedInput":view.protectedInput!,"fullInput":view.fullInput!,"toolCount":view.toolCount!,
        "outputReserve":view.outputReserve!,"protocolReserve":view.protocolReserve!,"minimumWindow":view.minimumWindow!,
        "maximumWindow":view.maximumWindow!,"selectedWindow":view.selectedWindow!,"canFit":view.canFit!,
        "requiresSummary":view.requiresSummary!,"measure":view.measure]
      print("E05 GUI",actual)
      for name in actual.keys {verify((actual[name] as! NSObject).isEqual(expected[name]),"E05 CLI=GUI "+name)}
      let cliAdvice=expected["advice"] as! [String:Any]
      print("E05 selection",selected,"fingerprint equality",fp == cliAdvice["fingerprint"] as? String)
      verify(selected == cliAdvice["selectedWindow"] as? UInt64,"E05 建议窗口")
      var next=s.profiles
      verify(next[0].setEditorContextBudget(Int(selected),protectedInput:view.protectedInput!),"E05 编辑器预算范围")
      func commit(_ fingerprint:String,_ ok:Bool) async {
        let application=ContextAdviceApplication(model:draft.id,previewRequest:raw,expectedFingerprint:fingerprint,selectedWindow:selected)
        await change("E05 建议保存",ok){s.saveConfiguration(models:next,providers:s.providers,contextAdviceApplication:application,completion:$0)}
      }
      if let other=cliAdvice["fingerprint"] as? String,other != fp {
        await commit(other,false)
        verify(saved().revision==2,"E05 CLI 指纹不可替代原生请求指纹")
      }
      await commit(String(repeating:"0",count:64),false)
      verify(saved().revision==2 && saved().models[0].contextAdviceReceipt==nil,"E05 错指纹不覆盖")
      try Data(fp.utf8).write(to:URL(fileURLWithPath:"gui-fingerprint"))
      if args.count>3 {return}
      await commit(fp,true)
      verify(saved().models[0].contextAdviceReceipt?.fingerprint==fp && saved().revision==3,"E05 回执落盘")
    default:fatalError()
    }
  }
}
