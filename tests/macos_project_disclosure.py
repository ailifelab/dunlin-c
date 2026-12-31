"""以可控的项目列表回调次序运行当前 Swift 逻辑，不访问应用或系统凭据。"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = root / "dunlin-copilot/macos/Sources/DunlinApp/Workspace"
store = (source / "ProjectStore.swift").read_text()
workspace = (source / "WorkspaceStore.swift").read_text()
view = (source / "WorkspaceView.swift").read_text()
scratch = Path(sys.argv[1]).resolve()
assert __debug__ and (root / "build").resolve() in scratch.parents and scratch.is_dir()


def method(name):
    start = store.index("  func " + name + "(")
    return store[start:store.index("\n  }", start) + 4]


property_line = next(s for s in workspace.splitlines() if "var pendingProjectList:" in s)
assert "store.toggleProjectExpansion(project.id)" in view
assert "pendingProjectList = nil" in workspace.split("if oldValue != identityEpoch {", 1)[1].split("}", 1)[0]
swift = r"""
import Foundation
struct ProjectRecord: Equatable {
  let id: String
  var expanded: Bool
  var revision: Int = 1
}
struct NoData {}
struct WorkspaceReply<T> {
  let ok: Bool
  let data: T?
  var error: String? = nil
}
final class WorkspaceStore {
  var projects = [ProjectRecord(id:"z", expanded:true), ProjectRecord(id:"a", expanded:true)]
  var lists = [(WorkspaceReply<[ProjectRecord]>) -> Void]()
  var writes = [(WorkspaceReply<NoData>) -> Void]()
  var values = [Bool]()
  var canBrowseProjects = true
  var error = ""
  func workspaceError(_ value:String?) -> String { value ?? "missing" }
  func workspaceRequest(_ body:[String:Any], as type:[ProjectRecord].Type,
                        completion:@escaping(WorkspaceReply<[ProjectRecord]>)->Void) {
    precondition(body["op"] as? String == "projects.list")
    lists.append(completion)
  }
  func workspaceRequest(_ body:[String:Any], as type:NoData.Type,
                        completion:@escaping(WorkspaceReply<NoData>)->Void) {
    precondition(body["op"] as? String == "projects.expanded")
    values.append(body["value"] as! Bool)
    writes.append(completion)
  }
""" + property_line + "\n" + method("reloadProjects") + "\n" + method("toggleProjectExpansion") + r"""
}
func expect(_ value: Bool, _ reason: String) {
  if !value { print("FAIL", reason); exit(1) }
  print("PASS", reason)
}
let s=WorkspaceStore()
var old=s.projects
old[1].revision=23
s.reloadProjects()
s.toggleProjectExpansion("z")
expect(!s.projects[0].expanded, "点击先折叠")
s.lists[0](.init(ok:true,data:old.reversed()))
expect(s.projects[1].id=="z" && !s.projects[1].expanded, "较早的列表返回不能撤销较新的折叠")
expect(s.projects[0].revision==23, "保留其他项目更新并按标识匹配重排")
s.writes[0](.init(ok:true,data:nil))
s.reloadProjects()
s.toggleProjectExpansion("z")
s.toggleProjectExpansion("z")
s.toggleProjectExpansion("a")
s.lists[1](.init(ok:true,data:old))
expect(s.values==[false,true,false,false] && s.projects.allSatisfy { !$0.expanded }, "两项目连续切换均以最后点击为准")
for i in 1...3 { s.writes[i](.init(ok:true,data:nil)) }
s.reloadProjects()
s.reloadProjects()
s.lists[3](.init(ok:true,data:[old[0]]))
s.lists[2](.init(ok:true,data:old))
expect(s.projects==[old[0]], "更新后的删除与外部展开不被旧列表覆盖")
s.toggleProjectExpansion("a")
expect(s.writes.count==4, "旧行不写已删项目")
s.toggleProjectExpansion("z")
s.writes[4](.init(ok:false,data:nil,error:"save failed"))
expect(s.error=="save failed" && s.lists.count==5, "保存失败可观察并回读")
s.lists[4](.init(ok:true,data:[old[0]]))
expect(s.projects==[old[0]], "回读纠正失败的本地状态")
s.reloadProjects()
s.toggleProjectExpansion("z")
s.lists[5](.init(ok:true,data:[]))
expect(s.projects.isEmpty, "本地展开记录不能复活已删除项目")
"""
with tempfile.TemporaryDirectory(dir=scratch) as tmp:
    path = Path(tmp)
    dev = Path(os.environ.get("DEVELOPER_DIR", "/Applications/Xcode.app/Contents/Developer"))
    env = dict(os.environ, HOME=tmp, CFFIXED_USER_HOME=tmp, TMPDIR=tmp + "/",
               DEVELOPER_DIR=str(dev), SDKROOT=str(dev / "Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"))
    src, binary = path / "Probe.swift", path / "Probe"
    src.write_text(swift)
    subprocess.run(["xcrun", "swiftc", "-module-cache-path", path / "cache", src, "-o", binary],
                   env=env, check=True)
    subprocess.run([binary], cwd=tmp, env=env, check=True, timeout=10)
