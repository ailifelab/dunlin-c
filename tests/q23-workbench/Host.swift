import AppKit
import SwiftUI
import CDesktop
import Foundation
import CryptoKit
import UniformTypeIdentifiers

typealias Object = [String: Any]

// 仅允许读取测试进程拥有的临时文件。不会弹出系统对话框。
final class NSOpenPanel {
    static var root = "", next: URL?
    var canChooseDirectories = false, canChooseFiles = false, allowsMultipleSelection = false
    var message = "", allowedContentTypes: [UTType] = []
    var url: URL?
    func runModal() -> NSApplication.ModalResponse {
        guard let value = Self.next else { return .cancel }
        precondition(value.resolvingSymlinksInPath().path.hasPrefix(Self.root+"/"))
        url=value
        Self.next=nil
        return .OK
    }
}

// 只替换文件导入与卸载的模态交互。对任意插件或模型申请一律拒绝。
final class NSAlert: AppKit.NSAlert {
    static var acceptFixture = false
    override func runModal() -> NSApplication.ModalResponse {
        if messageText.hasPrefix("卸载“") { return Self.acceptFixture ? .alertFirstButtonReturn : .alertSecondButtonReturn }
        if messageText == "替换此来源的本地缓存？" { return Self.acceptFixture ? .alertSecondButtonReturn : .alertFirstButtonReturn }
        return .alertSecondButtonReturn
    }
}

// 宿主不连接模型、密钥库、任务执行器和原生通知。
final class Callbacks: @unchecked Sendable {
    private let lock = NSLock()
    private var stopped = false
    var approve: (String,String) -> Int32 = { _,_ in 0 }
    var event: (String,String) -> Void = { _,_ in }
    func cancel() { lock.lock(); stopped=true; lock.unlock() }
    func isCancelled() -> Bool { lock.lock(); defer { lock.unlock() }; return stopped }
    func waitForDownload() {}
}

// 数据库只借给单一串行队列，待全部回调交付后关闭。
struct Handle: @unchecked Sendable { let raw: OpaquePointer }
struct LocalIdentity {let id:String}
struct Chat { let id:String, title:String, archived:Bool }
@MainActor final class WorkspaceStore: ObservableObject {
    var handle: Handle?
    var directory=URL(fileURLWithPath:CommandLine.arguments[1])
    var currentIdentity:LocalIdentity? = .init(id:"local")
    func workspaceError(_ error:String?) -> String { error ?? "未知读取错误" }
    let queue = DispatchQueue(label:"Dunlin.Q23.workbench")
    var identityEpoch:Int64=1, terminating=false, pluginClients=[PluginClient]()
    var pluginPages=[PluginPage](), pluginPageID="", route=""
    var selected:String?
    var chats=[Chat]()
    var selectedChat:Chat? { chats.first{$0.id==selected} }
    func refreshThemes() {}
    func reloadProjects() {}
    func reload() {}
    func persistDraft(_ id:String) {}
    func startNativePluginJobs() { preconditionFailure("不启动任务") }
    func refreshPresentations() {}
    func pollExtensionHealth() {}
    func workspaceRequest<T:Decodable>(_ body:Object,as:T.Type,completion:@escaping(WorkspaceReply<T>)->Void) {
        preconditionFailure("不执行技能绑定")
    }
}

// 所有原始回执仅驻留在本测试进程内。证据只输出动作、错误代码和断言所需的合成字段。
enum Trace {
    static var pending=0
    static var actions=[String](), replies=[Object]()
    static func begin(_ body:Object) {
        let op = body["op"] as! String
        precondition(!["ui.prompt","session.prompt"].contains(body["method"] as? String ?? ""))
        pending+=1
        actions.append(op)
    }
    static func end() { pending-=1 }
    static func record(_ pointer:UnsafeMutablePointer<CChar>) {
        let data = Data(String(cString:pointer).utf8)
        replies.append((try? JSONSerialization.jsonObject(with:data) as? Object) ?? [:])
    }
    static func drain() {
        let end=Date().addingTimeInterval(45)
        repeat {
            _=RunLoop.main.run(mode:.default,before:Date().addingTimeInterval(0.01))
            precondition(Date()<end, "原生请求未完成")
        } while pending>0
        precondition(actions.count==replies.count && pending==0)
    }
    static func log(_ start:Int) -> [String] {
        actions.indices.dropFirst(start).map{ i in
            let ok = replies[i]["ok"] as? Bool == true
            return actions[i]+"="+(ok ? "ok" : (replies[i]["error"] as? String ?? "invalid"))
        }
    }
}

// 背景只提供按钮在本进程隐藏窗口中的位置，不代替按钮动作。
struct PressMarker:NSViewRepresentable {
    func makeNSView(context:Context)->NSView {
        let marker=NSView()
        Screen.marker=marker
        return marker
    }
    func updateNSView(_ nsView:NSView,context:Context) {}
}

@MainActor enum Screen {
    static weak var marker:NSView?
    static var entered=0
    static let window:NSWindow = {
        let frame=NSRect(x:-22000,y:-22000,width:820,height:620)
        let value=NSWindow(contentRect:frame,styleMask:.borderless,backing:.buffered,defer:true)
        value.isReleasedWhenClosed=false
        return value
    }()
    static var target="", captured:Any?, view:NSView?
    static func capture<V>(_ value:V) {
        if String(describing:V.self)==target { captured=value }
    }
    // 仅遍历当前宿主自己的辅助功能树，不跨进程发事件。
    static func press(_ label:String) -> Bool {
        guard let view else { return false }
        view.layoutSubtreeIfNeeded()
        func visit(_ candidate:Any,_ depth:Int) -> Bool {
            guard depth<30,let item=candidate as? NSAccessibilityProtocol else{return false}
            if depth==0 { print("AX local child count",item.accessibilityChildren()?.count ?? 0) }
            if item.accessibilityRole() == .button &&
               (item.accessibilityLabel()==label || item.accessibilityTitle()==label) {
                return item.accessibilityPerformPress()
            }
            return (item.accessibilityChildren() ?? []).contains { visit($0,depth+1) }
        }
        if visit(view,0) {return true}
        guard let marker,marker.window===window,!window.isVisible,!window.isKeyWindow,
              marker.bounds.width>0,window.windowNumber>0 else { return false }
        let local=marker.convert(NSPoint(x:marker.bounds.midX,y:marker.bounds.midY),to:nil)
        guard window.contentView?.bounds.contains(local)==true else{return false}
        let start=entered
        // 只向测试宿主自己的 NSWindow 派发，不向系统或其他应用发送事件。
        for type in [NSEvent.EventType.leftMouseDown,.leftMouseUp] {
            let event=NSEvent.mouseEvent(with:type,location:local,modifierFlags:[],timestamp:ProcessInfo.processInfo.systemUptime,
                                         windowNumber:window.windowNumber,context:nil,eventNumber:1,clickCount:1,pressure:1)!
            window.sendEvent(event)
        }
        Trace.drain()
        print("AppKit local event",label,Int(local.x),Int(local.y),entered-start)
        return entered==start+1
    }

    static func mount<V:View>(_ root:V,_ store:WorkspaceStore)->V {
        target=String(describing:V.self)
        captured=nil
        marker=nil
        let host=NSHostingView(rootView:root.environmentObject(store))
        host.frame=NSRect(x:0,y:0,width:820,height:620)
        window.contentView=host
        view=host
        _=host.fittingSize
        host.layoutSubtreeIfNeeded()
        Trace.drain()
        precondition(host.window === window && !window.isKeyWindow && !window.isVisible && !NSApp.windows.contains(where:{$0.isVisible}))
        guard let value=captured as? V else { preconditionFailure("视图未绑定 "+target) }
        return value
    }
}
