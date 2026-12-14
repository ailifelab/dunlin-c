"""Compile the actual termination methods with a minimal store and the macOS C service."""
from pathlib import Path
import os,subprocess,sys
out=Path(sys.argv[1]).resolve()
out.mkdir()
state=out/'state'
state.mkdir(mode=0o700)
app=Path('dunlin-copilot/macos/Sources/DunlinApp')
source=(app/'Extensions/ExtensionsView.swift').read_text()
ref=(app/'Workspace/WorkspaceStore.swift').read_text()
swift=out/'Quit.swift'
swift.write_text('import Foundation\nimport CDesktop\n'+ref[ref.index('final class NativeStoreReference'):ref.index('final class NativeIdentityReference')]+'''
struct WorkspaceReply<T:Decodable>:Decodable {let ok:Bool;let error:String?;let data:T?}
func extensionReason(_ reason:String)->String {reason}
struct JSONValue:Decodable {}
struct ExtensionRow:Decodable {}
struct ExtensionFault:Decodable {let id:Int64}
@MainActor final class WorkspaceStore {
 var busy=false,terminating=false
 var extensionHealthTimer:Timer?, extensionHealthRequest:UUID?
 var extensionHealthEpoch=0,identityEpoch=0
 var extensionLastFault:Int64?
 var handle:NativeStoreReference?,configurationWorker:NativeStoreReference?
 let queue=DispatchQueue(label:"owner"),configurationQueue=DispatchQueue(label:"configuration")
 func refreshPluginPages(){}
 func refreshThemes(){}
 func beginExtensionHealthWatch(){}
 func extensionRequest<T:Decodable>(_ body:[String:Any],as:T.Type,duringPluginTermination:Bool=false,completion:@escaping(WorkspaceReply<T>)->Void){
  let owner=handle!,op=body["op"] as! String
  queue.async{
   let raw=dc_extensions_call(owner.raw,"{\\"op\\":\\""+op+"\\"}",nil)!
   let reply=try! JSONDecoder().decode(WorkspaceReply<T>.self,from:Data(String(cString:raw).utf8))
   dc_free(raw)
   DispatchQueue.main.async{completion(reply)}
  }
 }
'''+source[source.index('  func preparePluginTermination'):source.index('  func extensionRequest<T:Decodable>')]+'''
 func quit()async->String? {await withCheckedContinuation{ c in preparePluginTermination{c.resume(returning:$0)}}}
}
@main struct Test {
 @MainActor static func main() async {
  let s=WorkspaceStore()
  let owner=NativeStoreReference(raw:dc_open(CommandLine.arguments[1])!)
  s.handle=owner
  s.configurationWorker=NativeStoreReference(raw:dc_open_agent_worker(owner.raw)!)
  let other=dc_open_agent_worker(owner.raw)!
  let refused=await s.quit()
  guard refused=="extension_workers_still_open" else {exit(2)}
  print("PASS live worker blocks shutdown")
  dc_close(other)
  s.resumePluginHealthAfterQuitFailure()
  guard s.configurationWorker != nil else {exit(3)}
  s.configurationQueue.async{[worker=s.configurationWorker!] in
   Thread.sleep(forTimeInterval:0.05)
   withExtendedLifetime(worker){}
  }
  if let error=await s.quit(){print("FAIL idle quit",error);exit(4)}
  print("PASS idle quit after configuration queue drains")
 }
}
''')
core=Path('build/desktop/xcode-Debug')
deps=Path('build/native-deps/macos26')
cmd=['swiftc','-parse-as-library','-swift-version','5','-module-cache-path',str(out/'cache'),'-I',str(app.parent/'CDesktop'),'-Xcc','-Iinclude','-Xcc','-I'+str(deps/'include'),str(swift)]
cmd+=[str(core/f'lib{x}.a') for x in ['dunlin-desktop','dunlin','dunlin-kernel']]
cmd+=[str(deps/'lib/libjson-c.a'),'build/native-deps/media-current/lib/libcurl.a',str(deps/'lib/libssl.a'),str(deps/'lib/libcrypto.a')]
cmd+='-framework SystemConfiguration -framework Security -framework CoreFoundation -framework CoreServices -framework ImageIO -framework CoreGraphics -lsqlite3 -lxml2 -liconv -lz -lm'.split()
subprocess.run(cmd+['-o',str(out/'quit')],check=True)
sys.exit(subprocess.run([out/'quit',state],timeout=12,env=dict(os.environ,HOME=str(out))).returncode)
