"""独立编译 Swift 测试模块，排除应用主入口，只链接现有 C 测试库。"""
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from lab import (APP,SRC,HERE,ROOT,WORK,SWIFT,LIB,batch,private,record,metadata,require,
                 fingerprint,hashes,relative,subprocess,close)

MODULE="Q23Desktop"


def swift_flags(folder):
    return [str(SWIFT),"-swift-version","5","-DDEBUG","-target","arm64-apple-macosx26.0",
            "-I",str(SRC/"CDesktop"),"-Xcc","-I"+str(ROOT/"include"),
            "-module-cache-path",str(WORK/"cache"),"-parse-as-library","-Onone"]


def part(text,start,end):
    a=text.index(start)
    b=text.index(end,a)
    return text[a:b]


def join_helpers(out):
    data=APP/"Settings/DataSettingsView.swift"
    workspace=APP/"Workspace/WorkspaceStore.swift"
    original=data.read_text()
    # 仅用测试的本地路径和标题代替原生模态输入，队列、读写、回读及错误处理保留原字节。
    export=original[original.index("  func exportTranscript("):]
    guard=part(export,"    guard !busy","    let panel = NSSavePanel()")
    work=export[export.index("    queue.async {"):]
    rename=part(workspace.read_text(),"  func renameChat(","  func importModel()")
    start=part(rename,"    let epoch","      let a = NSAlert()")
    tail=rename[rename.index("      self.queue.async {"):]
    new=out/data.name
    joined=original+(HERE/"Bridge.swift").read_text()+"""
extension WorkspaceStore {
  func export23(_ chat: Chat, format: TranscriptFormat, at url: URL) {
"""+guard+work+"""
extension WorkspaceStore {
  func rename23(_ chat: Chat, title: String) {
"""+start+tail+"}\n"
    record(new,joined)
    return data,new


def build(name):
    out=batch(name)
    module=WORK/name
    module.mkdir()
    target=module/("lib"+MODULE+".dylib")
    files=sorted(p for p in APP.rglob("*.swift") if p!=APP/"App/App.swift")
    headers=list((SRC/"CDesktop").glob("*"))+list((ROOT/"include/dunlin").glob("*.h"))+list((ROOT/"include/dunlin/compact").glob("*.h"))
    log=metadata(files+headers+[HERE/"native.py",HERE/"Bridge.swift"])
    try:
        plain,joined=join_helpers(module)
        files[files.index(plain)]=joined
        log.update(joined=fingerprint(joined),files=len(files))
        with private("compiler") as (wd,env):
            args=swift_flags(module)+["-j","2","-enable-batch-mode","-driver-batch-count","3",
                "-module-name",MODULE,"-enable-testing","-emit-library","-emit-module",
                "-emit-module-path",str(module/(MODULE+".swiftmodule")),
                *map(str,files),str(LIB),"-o",str(target)]
            env["CLANG_MODULE_CACHE_PATH"]=str(WORK/"cache")
            log.update(cmd=args,swift=subprocess.check_output([str(SWIFT),"--version"],cwd=wd,env=env,text=True))
            with (out/"compile.log").open("xb") as stream:
                p=subprocess.run(args,cwd=wd,env=env,stdout=stream,stderr=subprocess.STDOUT,timeout=460)
            log["exit"]=p.returncode
            if not p.returncode:
                log["built"]=hashes([target,module/(MODULE+".swiftmodule")])
                print("build success",len(files),log["built"])
            else:
                print((out/"compile.log").read_text()[-1200:])
    finally:
        close(out,log)
    require(log["exit"]==0,"测试模块编译失败")


if __name__=="__main__":
    build(sys.argv[1])
