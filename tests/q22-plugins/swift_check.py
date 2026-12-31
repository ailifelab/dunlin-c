"""只编译插件页面、命令弹窗和工作台，不构建或启动应用。"""
from hashlib import sha256
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def read(name):
    path=directory/name
    data=path.read_bytes()
    print(sha256(data).hexdigest(),path)
    return data.decode()


def part(source,start,end):
    pos=source.index(start)
    return source[pos:source.index(end,pos)]


directory=Path("dunlin-copilot/macos/Sources/DunlinApp/Extensions")
workbench=read("PluginWorkbenchView.swift")
page=read("PluginPageView.swift")
sheet=read("ExtensionCommandSheet.swift")
client=read("PluginClientView.swift")
models=read("ExtensionsView.swift")
compiler=Path(os.environ["DEVELOPER_DIR"])/"Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc"
assert sys.platform=="darwin"
root=Path(os.environ["TMPDIR"]).resolve()
assert root.is_relative_to(Path(".tmp/q22-plugins").resolve())
# 外围宿主不连接用户状态。页面结构、JSON 模型、请求、弹窗和状态视图均取真实源码。
support=r'''
import SwiftUI
import AppKit
import CryptoKit
import Combine
struct Callbacks { func cancel() {} }
struct WorkspaceReply<T:Decodable>:Decodable { let ok:Bool, error:String?, data:T? }
struct Chat { let id,title:String; let archived:Bool }
struct ExtensionVersion: Decodable {
    struct Manifest:Decodable {
        struct Client:Decodable { let slots:[String] }
        let client:Client?
    }
    let version:String, manifest: Manifest
}
struct SheetDismissButton: View {
    init(_ label:String,dismiss:DismissAction) {}
    var body:some View { EmptyView() }
}
func extensionReason(_ code:String)->String { code }
@MainActor final class WorkspaceStore:ObservableObject {
    var selected:String?, selectedChat:Chat?, identityEpoch:Int64=0
    var pluginClients:[PluginClient]=[],pluginPages:[PluginPage]=[],chats:[Chat]=[]
    var themeScheme:ColorScheme?,pluginThemeDefinition:JSONValue?,pluginPresentationValues:JSONValue = .array([])
    var directory=URL(fileURLWithPath:NSTemporaryDirectory()),route="",pluginPageID:String?
    func extensionRequest<T:Decodable>(_ body:[String:Any],as:T.Type,cancel:Callbacks?=nil,
             completion:@escaping(WorkspaceReply<T>)->Void) { fatalError() }
    func reload() {}
    func reloadProjects() {}
    func refreshThemes() {}
    func pollExtensionHealth() {}
    func persistDraft(_ chat:String) {}
    func startNativePluginJobs() {}
    func pluginClientRequest(_ client:PluginClient,chat:String?,command:String,args:[String:Any],
                             reply:@escaping(Any?,String?)->Void) { fatalError() }
}
'''
sample=r'''
let wire = #"{"configurationHash":"old","commands":[{"arguments":"empty","command":"hello","declarationHash":"a"},{"arguments":"slash","command":"slash:owned","declarationHash":"b"},{"arguments":"schema","command":"tool:note","declarationHash":"c","parameters":[{"name":"text","type":"string","required":true}]}]}"#
let menu = try JSONDecoder().decode(PluginWorkbenchMenu.self,from:Data(wire.utf8))
precondition(menu.commands.map(\.title)==["hello","/owned","工具 · note"])
precondition(menu.commands[0].guidance.contains("{}"))
precondition(menu.commands[2].guidance=="text (string) 必填")
let active=PluginClient(source:"test",package:"board",version:"1",runtimeID:"owner",digest:"D",code:"",
                        config:.object([:]),slots:["dunlin.workbench"],instance:"live",presentationPublisher:false,storageScope:"schema:x")
let selection=menu.selection(menu.commands[2],client:active,epoch:3,chat:"first")
precondition(selection.version=="1" && selection.instance=="live" && selection.workbench?.chat=="first")
precondition(selection.workbench?.item.declarationHash=="c" && selection.workbench?.epoch==3)
precondition(selection.workbench?.owner==active.ownerID && selection.workbench?.configurationHash=="old")
let pageWire = #"{"storage":{"browserStorage":true,"managedStorage":false,"items":0,"bytes":2,"hash":"x","scope":"schema"},"presentation":{"published":true,"hash":"z","glow":true,"glass":{"mode":"mica","enabled":true,"blur":12.5,"frost":20,"brightness":80},"globalBytes":20,"selectedBytes":10}}"#
let details=try JSONDecoder().decode(PluginPageSummary.self,from:Data(pageWire.utf8))
precondition(details.presentation.glass?.blur==12.5 && details.storage.browserStorage && !details.storage.managedStorage)
print("PASS SwiftUI 局部编译、公开菜单参数、选择身份与展示摘要。未启动界面")
'''
source="\n".join((support,
    part(client,"struct PluginClient:","struct PluginClientDock:"),
    "struct PluginClientSurface: View {",part(client,"  let client:PluginClient,chat:","  static func storageID"),
    "var body:some View { EmptyView() } }",
    part(models,"struct NativeContribution:","// Every callback"),
    part(models,"struct ExtensionRow:","struct ExtensionFault:"),
    part(workbench,"private let companionTitles","struct ChatCompanions"),
    workbench[workbench.index("func pluginWorkbenchTitle"):],page,sheet,sample))
with tempfile.TemporaryDirectory(dir=root,prefix="swift-") as tmp:
    entry=Path(tmp)/"main.swift"
    entry.write_text(source)
    executable=Path(tmp)/"check"
    flags=[str(compiler),"-sdk",os.environ["SDKROOT"],"-module-cache-path",os.environ["SWIFT_MODULECACHE_PATH"]]
    subprocess.run([*flags,"-parse",*(directory/name for name in ("PluginWorkbenchView.swift",
                    "PluginPageView.swift","ExtensionCommandSheet.swift"))],check=True)
    subprocess.run([*flags,"-warnings-as-errors",entry,"-o",executable],check=True)
    subprocess.run([executable],check=True)
