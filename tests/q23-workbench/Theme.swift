// 使用生产协调器、受信包原页面和当前客户端实例。只转交托管存储与展示，不连接外站。
@MainActor private func mac2Theme(_ action:String,_ store:WorkspaceStore)->Object {
    store.refreshPluginPages()
    Trace.drain()
    var rows:Object = [:]
    if action=="theme-read" {
        store.extensionRequest(["op":"extensions.presentation.read"],as:JSONValue.self){ r in
            rows=["ok":r.ok,"error":r.error ?? ""]
            if let value=r.data { rows["value"]=value.formatted }
        }
        Trace.drain()
        return rows
    }
    guard let client=store.pluginClients.first(where:{$0.package=="dsh-catppuccin"}),
          client.presentationPublisher==true, client.instance != nil else {
        return ["error":"未取得受信活动发布者"]
    }
    var writes=0, methods=[String](), errors=[String]()
    let surface=PluginClientSurface(client:client,chat:"appearance",onFault:{ errors.append($0) },
        storageIdentity:"",slot:"settings.general.item",onRequest:{ method,args,reply in
            methods.append(method)
            guard ["storage.read","storage.write","theme.presentation"].contains(method) else {
                reply(nil,"离线验证只允许托管存储和展示")
                return
            }
            store.pluginClientRequest(client,chat:nil,command:method,args:args){value,error in
                if let error { errors.append(error) }
                if method=="theme.presentation" && error==nil { writes+=1 }
                reply(value,error)
            }
        })
    let coordinator=surface.makeCoordinator()
    let view=surface.testView(coordinator)
    precondition(!view.configuration.websiteDataStore.isPersistent && !Screen.window.isVisible)
    view.frame=NSRect(x:0,y:0,width:850,height:620)
    Screen.window.contentView=view
    defer {
        PluginClientSurface.dismantleNSView(view,coordinator:coordinator)
        Screen.window.contentView=nil
    }
    let end=Date().addingTimeInterval(20)
    while Date()<end && errors.isEmpty && writes==0 {
        _=RunLoop.main.run(mode:.default,before:Date().addingTimeInterval(0.05))
    }
    RunLoop.main.run(until:Date().addingTimeInterval(0.4))
    Trace.drain()
    var done=false, stats=""
    view.evaluateJavaScript("JSON.stringify([document.readyState,document.querySelectorAll('style').length,document.querySelectorAll('button').length])"){ value,_ in
        stats=value as? String ?? "";done=true
    }
    let until=Date().addingTimeInterval(2)
    while !done && Date()<until {
        _=RunLoop.main.run(mode:.default,before:Date().addingTimeInterval(0.05))
    }
    print("WEB PUBLISHER",client.package,client.version,view.url?.scheme ?? "nil",writes,methods,errors,stats)
    return ["publisher":true,"writes":writes,"methods":methods,"errors":errors,"dom":stats]
}
