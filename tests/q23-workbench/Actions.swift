@main @MainActor struct Driver {
    static func main() throws {
        let args=CommandLine.arguments
        precondition(args.count==3)
        let root=URL(fileURLWithPath:args[1]).resolvingSymlinksInPath()
        let home=URL(fileURLWithPath:ProcessInfo.processInfo.environment["HOME"]!).resolvingSymlinksInPath()
        precondition(root.deletingLastPathComponent()==home && root.lastPathComponent=="state")
        precondition(home.path.contains("/tests/q23-workbench/.scratch/tmp/"))
        NSOpenPanel.root=home.path
        let input=FileHandle.standardInput.readDataToEndOfFile()
        let steps=try JSONSerialization.jsonObject(with:input) as! [Object]
        _=NSApplication.shared.setActivationPolicy(.prohibited)
        let store=WorkspaceStore()
        // 授权列表独立只读。新写者会正常结算上轮遗留的待处理记录。
        let readOnly=steps.allSatisfy{$0["action"] as? String=="grants"}
        let catalog=readOnly ? nil : dc_identity_open(root.path)
        let db=readOnly ? nil : dc_open(root.path)
        if !readOnly {
            precondition(catalog != nil && db != nil && dc_bind_identity(db,"local")==1)
            store.handle=Handle(raw:db!)
        }
        store.selected="first"
        store.chats=[Chat(id:"first",title:"自有聊天",archived:false)]
        defer {
            store.handle=nil
            if let db { dc_close(db) }
            if let catalog { dc_identity_close(catalog) }
        }
        var results=[Object]()
        for step in steps {
            let action=step["action"] as! String
            let start=Trace.actions.count
            NSOpenPanel.next=(step["file"] as? String).map { URL(fileURLWithPath:$0) }
            NSAlert.acceptFixture=step["confirmFixture"] as? Bool == true
            var result=perform(action,step,store)
            Trace.drain()
            precondition(!NSApp.windows.contains(where:{$0.isVisible}))
            result["trace"]=Trace.log(start)
            result["action"]=action
            print("OFFSCREEN",action,Trace.log(start).joined(separator:","), "visible=0")
            fflush(stdout)
            results.append(result)
        }
        try JSONSerialization.data(withJSONObject:results,options:[.sortedKeys]).write(to:URL(fileURLWithPath:args[2]),options:.withoutOverwriting)
    }

    static func perform(_ action:String,_ step:Object,_ store:WorkspaceStore) -> Object {
        switch action {
        case "assets","restore","quiesce":
            let op=["assets":"extensions.assets","restore":"extensions.restore","quiesce":"extensions.quiesce"][action]!
            var request:Object=["op":op]
            if action=="assets" { request["path"]=step["path"] as? String ?? ProcessInfo.processInfo.environment["DUNLIN_TEST_DSH_ASSETS"]! }
            var result:Object=[:]
            store.extensionRequest(request,as:JSONValue.self) { r in
                result=["ok":r.ok,"error":r.error ?? ""]
                if let data=r.data { result["value"]=data.formatted }
            }
            Trace.drain()
            return result
        case "grants": return Screen.mount(GrantSettings(),store).test(step)
        case "menu","run","client":
            store.refreshPluginPages()
            Trace.drain()
            guard let client=store.pluginClients.first else { return ["unavailable":true] }
            if action=="client" { return pageRequest(step,client,store) }
            return Screen.mount(PluginWorkbenchView(client:client),store).test(step)
        case "web": return testWeb(step,store)
        case "catalog":
            return Screen.mount(CatalogView(initialKind:"plugin"),store).test(step)
        case "community":
            return Screen.mount(DiscoveryView(canInstall:true),store).test(step)
        case "policy":
            return Screen.mount(PluginFaultPolicySheet(),store).test(step)
        case "engine":
            return Screen.mount(CompatibilityView(),store).test(step)
        default:
            return Screen.mount(ExtensionsView(),store).test(action,step)
        }
    }
}

private extension ExtensionsView {
    func test(_ action:String,_ input:Object)->Object {
        reload()
        Trace.drain()
        if action=="import" { importLocal() }
        else if action=="python-disable" { disablePython() }
        else if action=="python" {
            pythonPath=input["path"] as! String
            configurePython()
        } else if action != "list" {
            let row=rows.first { candidate in
                (input["source"] as? String ?? candidate.source)==candidate.source &&
                    (input["package"] as? String ?? candidate.package)==candidate.package
            }!
            switch action {
            case "bind":
                bind(row,version:input["version"] as? String ?? row.version,enable:input["enable"] as! Bool,
                     confirmed:input["trusted"] as? Bool == true)
            case "remove": uninstall(row)
            case "config": return Screen.mount(PluginConfigurationSheet(row:row),store).test(input)
            case "switches": return Screen.mount(ExtensionSwitchHistory(row:row,close:{}),store).test(input)
            case "fault": return Screen.mount(PluginFaultDetail(row:row,close:{}),store).test(input)
            default: preconditionFailure(action)
            }
        }
        Trace.drain()
        let items:[Object]=rows.map { row in
            ["source":row.source,"package":row.package,"version":row.version,
             "active":row.active,"enabled":row.enabled,"versions":row.versions.map{$0.version},
             "quarantined":row.versions.filter{$0.quarantined}.map{$0.version},
             "permission":row.selected?.manifest.permissionModel ?? "",
             "capabilities":row.selected?.manifest.capabilities ?? [],
             "notice":extensionEnablePermissionDescription(row.selected?.manifest)]
        }
        return ["count":rows.count,"items":items,"error":error,"requested":requestedBinding != nil,
                "python":python?.healthy ?? false,"executable":python?.executable ?? "",
                "contributions":contributions.compactMap{$0.command}]
    }
}

private extension PluginConfigurationSheet {
    func test(_ input:Object)->Object {
        load()
        Trace.drain()
        let before=hash
        if let data=input["text"] as? String {
            text=data
            if let stale=input["stale"] as? String { hash=stale }
            Trace.drain()
            let pressed=Screen.press("保存")
            print("FORM config press",pressed)
            if !pressed { save() }
            Trace.drain()
        }
        let failure=error
        load()
        Trace.drain()
        return ["before":before,"hash":hash,"text":text,"error":failure]
    }
}

private extension PluginFaultPolicySheet {
    func test(_ input:Object)->Object {
        load()
        Trace.drain()
        let before=policy!.revision
        if let stale=input["stale"] as? Int {
            policy=PluginFaultPolicy(revision:stale,isolateNetworkFailure:isolateNetworkFailure,isolateRateLimit:isolateRateLimit)
        }
        if let value=input["network"] as? Bool {
            isolateNetworkFailure=value
            isolateRateLimit=input["rate"] as! Bool
            save()
            Trace.drain()
        }
        let failure=error, committed=saved
        load()
        Trace.drain()
        return ["before":before,"revision":policy!.revision,"network":isolateNetworkFailure,
                "rate":isolateRateLimit,"saved":committed,"error":failure ?? ""]
    }
}

private extension ExtensionSwitchHistory {
    func test(_ input:Object)->Object {
        load()
        Trace.drain()
        if let id=input["rollback"] as? String {
            rollback(records.first{$0.id==id}!)
            Trace.drain()
        }
        let items:[Object]=records.map {
            ["id":$0.id,"outcome":$0.outcome,"rollback":$0.rollback,"available":$0.rollbackAvailable]
        }
        return ["records":items,"error":error]
    }
}

private extension PluginFaultDetail {
    func test(_ input:Object)->Object {
        loadFault()
        Trace.drain()
        if let op=input["operation"] as? String {
            if op=="recover" { check() } else { precondition(op=="enable"); enable() }
            Trace.drain()
        }
        return ["checked":checked,"active":active,"error":error,"fault":fault?.id ?? -1,"isolated":isolatedRecoveryTrial]
    }
}

private extension CompatibilityView {
    func test(_ input:Object)->Object {
        reload()
        Trace.drain()
        if let path=input["path"] as? String { node=path }
        switch input["method"] as! String {
        case "detect": inspect()
        case "enable": prepare(false)
        case "disable": disable()
        case "plan", "switch":
            reviewEngine(rollback:input["rollback"] as? Int64,assetDigest:input["asset"] as? String)
            Trace.drain()
            if let plan=engineReview,input["method"] as? String=="switch" { switchEngine(plan) }
        case "history": break
        default: preconditionFailure("不支持的兼容动作")
        }
        Trace.drain()
        loadEngineHistory()
        Trace.drain()
        let history:[Object]=engineHistory?.receipts.map{["id":$0.id,"state":$0.state,"stopped":$0.oldStopped]} ?? []
        return ["detected":detected?.action ?? "","healthy":status?.healthy ?? false,"error":error,
                "enabled":status?.enabled ?? false,"node":status?.node ?? "","generation":status?.generation ?? -1,
                "review":engineReview != nil,"history":history,"phases":seenPhases]
    }
}

private extension GrantSettings {
    func test(_ input:Object)->Object {
        history=input["history"] as! Bool
        originKind="extension"
        sourceInput=input["source"] as! String
        packageInput=input["package"] as! String
        applyTextFilters()
        load()
        Trace.drain()
        let records:[Object]=rows.map {
            ["id":$0.id,"allowed":$0.allowed,"status":$0.status,"kind":$0.origin?.kind ?? "",
             "version":$0.origin?.version ?? "","execution":$0.execution?.status ?? ""]
        }
        return ["records":records,"error":error]
    }
}

private extension PluginWorkbenchView {
    func test(_ input:Object)->Object {
        refreshMenu()
        refreshSummary()
        Trace.drain()
        guard let menu else { return ["unavailable":true] }
        if input["action"] as? String == "menu" {
            return ["commands":menu.commands.map{$0.command},"pages":store.pluginPages.map{$0.id},
                    "storage":summary?.storage.hash ?? "","published":summary?.presentation.published ?? false]
        }
        guard let item=menu.commands.first(where:{$0.command == input["name"] as? String}) else {
            return ["unlisted":true]
        }
        let selection=menu.selection(item,client:client,epoch:store.identityEpoch,chat:store.selected)
        if input["stale"] as? Bool==true { store.identityEpoch+=1 }
        let view=Screen.mount(ExtensionCommandSheet(selection:selection),store)
        return view.test(input)
    }
}

private extension ExtensionCommandSheet {
    func test(_ input:Object)->Object {
        arguments=input["json"] as? String ?? "{}"
        commandInput=input["line"] as? String ?? ""
        attachChat=input["chat"] as? Bool == true
        Trace.drain()
        let pressed=Screen.press("执行")
        print("FORM command press",pressed)
        if !pressed { run() }
        Trace.drain()
        return ["error":error,"result":result,"pressed":pressed,"busy":busy]
    }
}

@MainActor private func pageRequest(_ input:Object,_ client:PluginClient,_ store:WorkspaceStore)->Object {
    let command=input["command"] as! String
    let arguments=input["arguments"] as? Object ?? [:]
    let permitted=["storage.read","storage.write","config.set","theme.presentation","native.snapshot",
                   "native.session.read","native.session.create","native.session.fork","native.session.archive",
                   "native.session.unarchive","native.session.rename","native.draft.set","native.workspace.create",
                   "native.workspace.update","native.session.open","native.plugin.open","native.remoteSession",
                   "native.jobs.list","native.jobs.observe","native.jobs.kill"]
    precondition(permitted.contains(command))
    if command=="native.remoteSession" {
        precondition(["list","canOpenWorkspacePath","read"].contains(arguments["method"] as? String ?? ""))
    }
    var reply:Object?
    store.pluginClientRequest(client,chat:"first",command:command,args:arguments) { value,error in
        reply=["error":error ?? "","data":value ?? NSNull(),"selected":store.selected ?? "","route":store.route]
    }
    Trace.drain()
    precondition(reply != nil)
    return reply!
}

@MainActor private var cachedReview: CatalogDependencyReview?

private extension CatalogView {
    func test(_ input:Object)->Object {
        reload()
        Trace.drain()
        let method=input["method"] as! String
        if method=="add" {
            title=input["title"] as! String
            url=input["url"] as! String
            key=input["key"] as! String
            add()
        } else if method=="accept" {
            let sheet=Screen.mount(CatalogDependencyReviewSheet(review:cachedReview!,onInstalled:{}),store)
            return sheet.submit()
        } else if method != "list" {
            let source=sources.first { $0.id == (input["source"] as? String ?? $0.id) }!
            switch method {
            case "rename":
                renamedTitle=input["title"] as! String
                renameSource(source)
            case "remove","restore": changeSource(source,method=="restore")
            case "refresh": refresh(source)
            case "verify": importCatalog(source)
            case "offline","download","plan":
                let entry=source.entries.first { $0.id==input["package"] as! String }!
                let version=entry.versions.first { $0.version==input["version"] as! String }!
                if method=="plan" {
                    let page=CatalogPackageDetail(source:source,entry:entry,initialVersion:version.version,
                             scope:"global",scopeID:"",busy:false,showTitle:true,back:{},reload:{},reviewAsset:{_ in},install:{_,_,_ in})
                    return Screen.mount(page,store).plan(version.version)
                }
                install(source,entry,version,offline:method=="offline",destination:nil)
            default: preconditionFailure(method)
            }
        }
        Trace.drain()
        let items:[Object]=sources.map { row in
            ["id":row.id,"title":row.title,"revision":row.revision,"enabled":row.enabled,
             "entries":row.entries.map{$0.id},"versions":row.entries.flatMap{$0.versions}.count,
             "installed":row.entries.flatMap{$0.versions}.filter{$0.installed}.map{$0.digest},
             "assets":row.entries.flatMap{$0.versions}.compactMap{$0.reviewableAssetDigest}]
        }
        return ["items":items,"status":status,"error":error]
    }
}

private extension CatalogPackageDetail {
    func plan(_ target:String)->Object {
        loadDependencyReview(target)
        Trace.drain()
        cachedReview=dependencyReview
        return ["digest":dependencyReview?.planDigest ?? "","items":dependencyReview?.items.map{$0.package} ?? [],
                "error":dependencyReviewError]
    }
}

private extension CatalogDependencyReviewSheet {
    func submit()->Object {
        install()
        Trace.drain()
        return ["installed":installed,"status":status]
    }
}

private extension DiscoveryView {
    func test(_ input:Object)->Object {
        reload()
        Trace.drain()
        let method=input["method"] as! String
        if method=="add" {
            title=input["title"] as! String
            url=input["url"] as! String
            send_add()
        } else if method != "list" {
            let source=sources.first { $0.id==(input["source"] as? String ?? $0.id) }!
            switch method {
            case "sync": send_sync(source)
            case "remove": send_remove(source)
            case "import": importIndex(source)
            case "versions","install","cancel":
                let entry=source.entries.first{$0.name==input["package"] as! String}!
                chooseVersion(entry)
                Trace.drain()
                if method=="cancel" { installing=nil }
                if method=="install" && versionError.isEmpty && !availableVersions.isEmpty {
                    let target=input["version"] as! String
                    precondition(availableVersions.contains(target))
                    version=target
                    install(entry)
                    installing=nil
                }
            default: preconditionFailure(method)
            }
        }
        Trace.drain()
        let items:[Object]=sources.map{row in
            ["id":row.id,"title":row.title,"entries":row.entries.map{$0.name},"urls":row.entries.map{$0.url}]
        }
        return ["sources":items,"versions":availableVersions,"versionError":versionError,"message":error]
    }
}
