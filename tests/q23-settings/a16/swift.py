"""只截取正式界面的数据类型、移除和提示逻辑。宿主同步转发到新 SDK。"""
from pathlib import Path
import sys
v=Path("dunlin-copilot/macos/Sources/DunlinApp/Settings/RemoteHostsSettingsView.swift").read_text()
def cut(a,b):
    i=v.index(a)
    return v[i:v.index(b,i)]
Path(sys.argv[1]).write_text("import Foundation\nimport CDesktop\n"+
    cut("private struct RegisteredRemoteHost:", "private struct RemoteHostDraft:")+
    cut("private func remoteHostIssue(", "struct RemoteHostsSettingsView:")+'''
private struct NoData: Decodable {}
private struct Reply: Decodable { let ok: Bool; let error: String? }
private final class Harness {
  let raw: OpaquePointer
  init(_ s: OpaquePointer) { raw=s }
  var working=false, busy=false, configurationReady=true
  var loadedEpoch=1, identityEpoch=1, issue="", calls=0
  var store: Harness { self }
  func load(feedback:String) { issue=feedback }
  func workspaceRequest(_ q:[String:Any], as:NoData.Type, _ result:(Reply)->Void) {
    calls += 1
    let data=try! JSONSerialization.data(withJSONObject:q)
    let response=dc_workspace_request(raw,String(decoding:data,as:UTF8.self))!
    defer { dc_free(response) }
    result(try! JSONDecoder().decode(Reply.self,from:Data(String(cString:response).utf8)))
  }
'''+cut("  private func remove(_ value:", "\n}\n\nprivate struct RemoteHostEditor")+'''
  func run(_ name:String,_ rev:Int64,_ expected:Int32) {
    let value=RegisteredRemoteHost(name:name,host:"127.0.0.1",port:2222,user:"fixture",identity:"/nonexistent/private",known_hosts:"/nonexistent/known",revision:rev)
    loadedEpoch=0
    remove(value)
    precondition(calls==0)
    loadedEpoch=1
    remove(value)
    precondition(!working && calls==1 && !issue.contains("private"))
    let prefix=["已移除","本机任务仍在使用","无法核对本机任务","名称已存在"]
    precondition(issue.hasPrefix(prefix[Int(expected)]))
    print("PASS Swift",issue)
  }
}
@_cdecl("verify_swift")
public func verify(_ s:OpaquePointer,_ name:UnsafePointer<CChar>,_ rev:Int64,_ expected:Int32) {
  Harness(s).run(String(cString:name),rev,expected)
}
''')
