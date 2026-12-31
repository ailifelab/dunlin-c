"""用当前 macOS 生产 Swift 的视图和请求方法构建隔离测试宿主。"""
from hashlib import sha256
import os
from pathlib import Path
import shlex
import subprocess
import sys

test = Path(__file__).resolve().parent
scratch = test/".scratch"
base = test.parents[1]
sources = base/"dunlin-copilot/macos/Sources"
library = Path(os.environ.get("DUNLIN_WORKBENCH_SDK", base/"build/q22-h/libdunlin-test.dylib")).resolve(strict=True)
assert sys.platform == "darwin" and Path(os.environ["HOME"]).is_relative_to(scratch)


def read(path):
    data = path.read_bytes()
    print(sha256(data).hexdigest(), path.relative_to(base), flush=True)
    return data.decode()


def source(path):
    return read(sources/"DunlinApp"/(path+".swift"))


def extract(raw, *parts):
    # 固定本轮源文件的选段，缺少方法、类型或调用将无法编译或运行。
    rows = raw.splitlines()
    return "\n".join("\n".join(rows[start-1:end]) for start, end in parts)+"\n"


def capture(raw, name):
    # 在真实视图的 body 中取回已绑定 @State 与环境的同一份视图。
    start = raw.index("struct "+name+":")
    pos = raw.index("{", raw.index("var body:", start))+1
    return raw[:pos]+"\n    let _ = Screen.capture(self)\n"+raw[pos:]


# 跳过涉及其他团队功能及原生窗口调度的容器外壳，保留字段、回调和界面操作方法。
probe = "  var body:some View { let _ = Screen.capture(self); Color.clear.frame(width:420,height:220) }\n"
ext = source("Extensions/ExtensionsView")
cat = source("Extensions/CatalogView")
page = source("Extensions/PluginPageView")
client = source("Extensions/PluginClientView")
work = source("Extensions/PluginWorkbenchView")
sheet = source("Extensions/ExtensionCommandSheet")
fault = source("Extensions/PluginFaultLogView")
discovery = source("Providers/DiscoveryView")
model = source("Providers/Models")
workspace = source("Workspace/WorkspaceStore")
nav = source("App/NavigationControls")
grant = source("Agent/GrantStore")
reader = source("Agent/TrajectoryView")
assert "func extensionRequest" in extract(ext,(199,199))
assert "func catalogRequest" in extract(cat,(98,98))
assert "func pluginClientRequest" in extract(client,(284,284))
code = read(test/"Host.swift")+"\n"+nav+"\n"
code += extract(model,(303,337))+extract(ext,(1,148))
code += "extension WorkspaceStore {\n"+workspace[workspace.index("  nonisolated func decode<T:"):workspace.index("  func reload(refreshMessages:")]+extract(ext,(199,229))+"}\n"
code += extract(client,(1,20))+"extension WorkspaceStore {\n"+extract(client,(284,None))
# WebKit 单独传入正式协调器，保留 makeNSView 的配置、内容策略和 URL 处理。
code += extract(client,(34,266))
initializer = extract(client,(60,69)).replace("func makeNSView(context:Context)", "func testView(_ agent:Coordinator)").replace("context.coordinator","agent")
assert "func testView" in initializer
code += "private extension PluginClientSurface {\n"+initializer+"}\n"
code += read(test/"Web.swift")+"\n"
code += extract(page,(1,27))
code += extract(work,(1,10),(188,282))+probe+extract(work,(321,None))
code += extract(ext,(278,306))+probe+extract(ext,(542,589),(600,631))+"}\n"
code += extract(ext,(635,651))+probe+extract(ext,(806,940),(941,949))+probe+extract(ext,(997,1142))
code += extract(fault,(264,277))+probe+extract(fault,(355,None))
code += sheet+"\n"
code += extract(model,(418,484))
code += extract(grant,(75,77),(79,95),(98,136))+probe+"}\n"
code += "extension WorkspaceStore {\n"+extract(reader,(240,255)).replace(
    "DispatchQueue.global(qos:", "Trace.begin(body)\n    DispatchQueue.global(qos:").replace(
    "if self.identityEpoch == epoch { completion(result)", "Trace.end(); if self.identityEpoch == epoch { completion(result)")+"}\n"
stop = extract(ext,(731,731)).split('Button("停用"){',1)[1].strip()
assert stop.endswith("}}") and '"python.disable"' in stop
code += "private extension ExtensionsView {func disablePython(){"+stop[:-3]+"}}\n"
code += extract(cat,(1,135),(137,138))+probe
code += "  private func renameSource(_ source:CatalogSource) {\n"+extract(cat,(253,253))+"}\n"
code += extract(cat,(272,361),(429,446),(453,453))+probe+extract(cat,(540,553))+"}\n"
code += extract(cat,(560,568))+probe+extract(cat,(604,None))
code += extract(discovery,(1,49))+probe+extract(discovery,(121,None))
for name in ["PluginConfigurationSheet", "PluginFaultPolicySheet", "ExtensionCommandSheet"]:
    code = capture(code,name)
# 只观察送入两条原生队列的请求、C 回执和回调完成。业务参数、解码和错误分支均保留。
assert code.count("queue.async {") == 2
code = code.replace("queue.async {", "Trace.begin(body)\n    queue.async {")
code = code.replace("defer { dc_free(pointer) }", "defer { dc_free(pointer) }\n    Trace.record(pointer)")
code = code.replace("DispatchQueue.main.async{if self.identityEpoch==epoch {completion(result)}}",
                    "DispatchQueue.main.async{Trace.end();if self.identityEpoch==epoch {completion(result)}}")
code = code.replace("guard self.identityEpoch == epoch else { return }",
                    "Trace.end(); guard self.identityEpoch == epoch else { return }",1)
assert code.count("Trace.end()")==3
# 社区页这三个请求来自原按钮闭包，保留原始字段与 ID 生成方式。
for key in ("add", "sync", "remove"):
    prefix = 'request(["op":"catalog.community.' + key + '"'
    start = discovery.index(prefix)
    snippet = discovery[start:discovery.index("])",start)+2]
    param = "" if key == "add" else "_ source:CommunitySource"
    code += "private extension DiscoveryView { func send_"+key+"("+param+"){"+snippet+"} }\n"
# 坐标来自同一表单中真实按钮的背景视图，便于在进程内测试按压。
for text in ['Button("执行"){run()}', 'Button("保存",action:save)']:
    assert code.count(text)==1
    code = code.replace(text,text+".background(PressMarker())")
code = code.replace("  private func run(){\n    let object:", "  private func run(){\n    Screen.entered+=1\n    let object:")
code = code.replace("  private func save(){\n    guard text.utf8", "  private func save(){\n    Screen.entered+=1\n    guard text.utf8")
assert code.count("Screen.entered+=1")==2
code += "\n"+read(test/"Actions.swift")+"\n"
resource = scratch/"ExtensionAssets"
assets = Path(os.environ["DUNLIN_TEST_DSH_ASSETS"]).resolve(strict=True)
if not resource.exists():
    resource.symlink_to(assets, target_is_directory=True)
assert resource.is_symlink() and resource.resolve()==assets
target = scratch/"Offscreen.swift"
target.write_text(code)
print("compiledSource", sha256(code.encode()).hexdigest())
exe = scratch/"workbench"
args = [os.environ["DEVELOPER_DIR"]+"/Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc",
        "-parse-as-library","-swift-version","5","-Onone","-target","arm64-apple-macosx26.0",
        "-module-cache-path",str(scratch/"modules"),"-sdk",os.environ["SDKROOT"],
        "-I",str(sources/"CDesktop"),"-Xcc","-I"+str(base/"include"),str(target),
        str(library),"-o",str(exe)]
print(shlex.join(args),flush=True)
subprocess.run(args,check=True,cwd=scratch)
print("host",sha256(exe.read_bytes()).hexdigest(),"sdk",sha256(library.read_bytes()).hexdigest())
