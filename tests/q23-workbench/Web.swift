// 用同一个活动客户端挂载真实本机 WebKit。空浏览器身份走生产的非持久分支。
@MainActor private func testWeb(_ input:Object,_ store:WorkspaceStore)->Object {
    store.refreshPluginPages()
    Trace.drain()
    guard let client=store.pluginClients.first, client.package=="q23-owned-web",
          client.slots?.contains("settings.general.item")==true else { return ["error":"客户端未激活"] }
    let a=PluginClientSurface.storageID("owned-a",client:client)
    let b=PluginClientSurface.storageID("owned-b",client:client)
    precondition(a != b && a==PluginClientSurface.storageID("owned-a",client:client))
    var calls=[String](),faults=[String]()
    let surface=PluginClientSurface(client:client,chat:"first",onFault:{ faults.append($0) },
        storageIdentity:"",slot:"settings.general.item",onRequest:{ method,args,reply in
            calls.append(method)
            if method=="ui.close" { reply(true,nil);return }
            guard ["storage.read","storage.write"].contains(method) else { reply(nil,"仅自有存储");return }
            store.pluginClientRequest(client,chat:"first",command:method,args:args,reply:reply)
        })
    let owner=surface.makeCoordinator()
    guard let js=owner.assets["/runtime.js"] else {return ["error":"未加载本地 Web 资产"]}
    let digest=SHA256.hash(data:js.0).map{String(format:"%02x",$0)}.joined()
    precondition(digest==input["digest"] as? String)
    let view=surface.testView(owner)
    view.frame=NSRect(x:0,y:0,width:800,height:480)
    Screen.window.contentView=view
    defer {
        PluginClientSurface.dismantleNSView(view,coordinator:owner)
        Screen.window.contentView=nil
    }
    precondition(!view.configuration.websiteDataStore.isPersistent && !Screen.window.isVisible)
    var result="",clicked=false
    let end=Date().addingTimeInterval(20)
    let desired=input["expected"] as! String
    while Date()<end && faults.isEmpty {
        var done=false
        let click=input["click"] as? Bool==true && !clicked
        let script="""
        (()=>{const button=document.getElementById('test-owned');if(!button)return '';
        if(\(click)){button.click();return 'pressed';}
        return button.textContent;})()
        """
        view.evaluateJavaScript(script) { value, error in
            if error==nil,let value=value as? String { result=value }
            done=true
        }
        repeat {
            _=RunLoop.main.run(mode:.default,before:Date().addingTimeInterval(0.04))
        } while !done && Date()<end
        if result=="pressed" {clicked=true}
        if result==desired && (input["click"] as? Bool != true || (clicked && calls.contains("storage.write"))) { break }
        RunLoop.main.run(until:Date().addingTimeInterval(0.08))
    }
    Trace.drain()
    print("WEB",view.url?.scheme ?? "nil",result,"click",clicked,"RPC",calls,"faults",faults)
    return ["error":faults.joined(separator:","),"button":result,"clicked":clicked,"calls":calls,"hash":digest]
}
