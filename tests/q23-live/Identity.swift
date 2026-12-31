@testable import Dunlin_Copilot
import AppKit
import CDesktop

@main struct IdentityTrial {
  @MainActor static func main() async throws {
    setbuf(stdout,nil)
    let app=NSApplication.shared
    precondition(app.activationPolicy() == .prohibited)
    let root=URL(fileURLWithPath:CommandLine.arguments[1])
    let store=WorkspaceStore()
    func wait(_ label:String,_ ready:()->Bool) async throws {
      for _ in 0..<600 {
        precondition(!app.isActive)
        if ready(){return}
        try await Task.sleep(for:.milliseconds(40))
      }
      print("TIMEOUT",label,store.error)
      throw NSError(domain:label,code:1)
    }
    #if Q23_PREFS_V2
    // 首次使用允许读取默认值。核对已保存偏好时，缺失的私有文件不能充当保存成功。
    let empty=root.appendingPathComponent("empty")
    try FileManager.default.createDirectory(at:empty,withIntermediateDirectories:false)
    precondition(store.decode(dc_read_macos_preferences(empty.path,0),as:DesktopSettings.self) != nil)
    precondition(dc_read_macos_preferences(empty.path,1)==nil)
    #endif
    var previous:Int64 = -1
    for (step,id) in ["local","other","local","broken","other","local"].enumerated() {
      if step>0 {
        try await wait("idle"){store.canRequestIdentitySwitch && !store.busy}
        let target=store.identities.first{$0.id==id}!
        store.switchIdentity(target)
      }
      try await wait(id){store.currentIdentity?.id==id && store.identityEpoch>previous &&
        !store.busy && store.configurationReady && store.inboundMCP != nil && store.chats.contains{$0.id=="owned"}}
      let epoch=store.identityEpoch
      let mode=store.generalPreferences.defaultPermissionMode
      let expected=id=="other" ? "agent":"request"
      let config=store.directory.appendingPathComponent("settings.json")
      let before=try Data(contentsOf:config)
      #if Q23_PREFS_V2
      let read=store.decode(dc_read_macos_preferences(store.directory.path,0),as:DesktopSettings.self)
      #else
      let read=store.decode(dc_read_macos_preferences(store.directory.path),as:DesktopSettings.self)
      #endif
      print("identity",step,id,epoch,"GUI",mode,"C",read?.general?.defaultPermissionMode ?? "invalid")
      precondition(mode==expected)
      if id=="broken" {
        precondition(read==nil)
        store.saveSettings()
        let after=try Data(contentsOf:config)
        precondition(before==after && store.error.contains("设置"))
        print("PASS invalid file preserved")
      } else {
        precondition(read?.general?.defaultPermissionMode==expected)
        store.saveSettings()
        let after=try JSONDecoder().decode(DesktopSettings.self,from:Data(contentsOf:config))
        precondition(after.general?.defaultPermissionMode==expected)
        #if Q23_PREFS_V2
        let persisted=store.decode(dc_read_macos_preferences(store.directory.path,1),as:DesktopSettings.self)
        precondition(persisted?.general?.defaultPermissionMode==expected)
        #endif
      }
      let marker=root.appendingPathComponent("seen-\(step)")
      try Data(id.utf8).write(to:marker,options:.atomic)
      try await wait("Command"){ FileManager.default.fileExists(atPath:marker.path+".ok") }
      previous=epoch
    }
    store.stopInboundMCP()
    print("PASS switch and restore")
  }
}
