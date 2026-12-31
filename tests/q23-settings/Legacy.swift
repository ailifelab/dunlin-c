  // 串行驱动目录切换，只保留身份目录读写、偏好赋值与真实身份选择，不加载凭据或插件。
  func switchPreferences(_ target:String, catalog:Native) {
    let openMemory=false
    saveSettings()
    let response=decode(dc_identity_request(catalog.raw,"{\"op\":\"list\"}"),as:WorkspaceReply<[DesktopIdentity]>.self)!
    let identity=response.data!.first { $0.id==target }!
    let epoch=response.data!.first { $0.selected }!.epoch
    let path=identity.directory
    let raw=dc_open(path)!
    precondition(dc_bind_identity(raw,identity.id) != 0)
    // SWITCH_READ
    // SWITCH_SELECT
    precondition(result?.ok==true && result?.data?.first(where:{$0.selected})?.id==target)
    dc_close(handle!.raw)
    handle=Native(raw:raw)
    currentIdentity=Principal(id:target)
    identityEpoch=result!.data!.first(where:{$0.selected})!.epoch
    directory=URL(fileURLWithPath:path,isDirectory:true)
    error=""
    // SWITCH_APPLY
    print("切换到",target,"epoch",identityEpoch,"权限",generalPreferences.defaultPermissionMode,"主题",theme,"失败提示",!error.isEmpty)
  }
  func legacy(_ phase:String,catalog:Native) {
    let file=directory.appendingPathComponent("settings.json")
    let original=try? Data(contentsOf:file)
    restoreDesktopSettings()
    precondition((try? Data(contentsOf:file))==original)
    if phase=="legacy-reject" {
      precondition(!error.isEmpty && generalPreferences.defaultPermissionMode=="request")
      error=""
      theme="dark"; saveSettings()
      precondition(!error.isEmpty && (try? Data(contentsOf:file))==original)
      print("拒绝启动损坏偏好，后续主题保存未覆盖")
      return
    }
    precondition(error.isEmpty)
    let mode=CommandLine.arguments[3]
    precondition(generalPreferences.defaultPermissionMode==mode)
    if phase=="legacy-reopen" {
      precondition(theme=="light" && generalPreferences.sendKey == .commandReturn)
      print("CLI 编辑后冷启动",mode,theme,generalPreferences.sendKey.rawValue)
      return
    }
    precondition(theme=="system" && !showReasoning && profileID.isEmpty)
    if phase=="legacy-limit" {
      profileID=String(repeating:"x",count:65536)
      saveSettings()
      precondition(error.contains("64 KiB") && (try? Data(contentsOf:file))==original)
      return
    }
    theme="dark"; generalPreferences.sendKey = .commandReturn
    switchPreferences("other",catalog:catalog)
    if phase=="legacy-invalid-target" {
      precondition(!error.isEmpty && generalPreferences.defaultPermissionMode=="request")
      switchPreferences("local",catalog:catalog)
    } else {
      precondition(error.isEmpty && theme=="system" && generalPreferences.sendKey == .returnKey)
      precondition(generalPreferences.defaultPermissionMode==CommandLine.arguments[4])
      theme="light"; generalPreferences.textSize = .large
      switchPreferences("local",catalog:catalog)
    }
    precondition(error.isEmpty && theme=="dark" && generalPreferences.defaultPermissionMode==mode)
    precondition(generalPreferences.sendKey == .commandReturn && generalPreferences.textSize == .standard)
    precondition(PreferenceSnapshot.general(generalPreferences,theme,showReasoning).read(in:directory)==[])
  }
