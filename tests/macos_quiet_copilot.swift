typealias Handle = UnsafeMutableRawPointer?
typealias TextKey = UnsafePointer<CChar>?
typealias Secret = UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?
struct CallbackVault {
  let user: Handle
  let load: @convention(c) (Handle,TextKey,Secret) -> Int32
  let save: @convention(c) (Handle,TextKey,TextKey) -> Int32
}
typealias dc_deepseek_vault = CallbackVault
typealias dc_plan_vault = CallbackVault
struct NetworkVault {
  let user: Handle
  let load: @convention(c) (Handle,TextKey,TextKey,Secret) -> Int32
  let save: @convention(c) (Handle,TextKey,TextKey,TextKey) -> Int32
}
typealias dc_mcp_vault = NetworkVault
typealias dc_web_search_vault = NetworkVault
let testHandle = OpaquePointer(bitPattern: 1)!
var account: CallbackVault!
var network: NetworkVault!
var migrations: [String] = []
var domains: [String] = []
func dc_free(_ p:UnsafeMutablePointer<CChar>) { free(p) }
func dc_plan_account_open(_ dir:String,_ kind:String,_ v:inout CallbackVault,_ extra:Handle)->OpaquePointer? {
  account=v
  return testHandle
}
func dc_deepseek_account_open(_ dir:String,_ v:inout CallbackVault,_ extra:Handle)->OpaquePointer? {
  account=v
  return testHandle
}
func dc_mcp_set_vault(_ db:OpaquePointer,_ v:inout NetworkVault) { network=v }
func dc_web_search_set_vault(_ db:OpaquePointer,_ v:inout NetworkVault) { network=v }
func inspect(_ v:dc_macos_vault)->Int32 {
  domains.append(String(cString:v.service))
  guard v.allow_interaction==0,let p=v.authentication_context else {
    interactive.append(String(cString:v.service))
    return 0
  }
  precondition(Unmanaged<LAContext>.fromOpaque(p).takeUnretainedValue().interactionNotAllowed)
  return 1
}
func dc_macos_vault_load(_ v:inout dc_macos_vault,_ key:TextKey,_ out:Secret)->Int32 { inspect(v) }
func dc_macos_vault_save(_ v:inout dc_macos_vault,_ key:TextKey,_ value:TextKey)->Int32 { inspect(v) }
func dc_macos_data_vault_load(_ v:inout dc_macos_vault,_ g:String,_ key:TextKey,_ out:Secret)->Int32 {
  precondition(g==fixtureGroup)
  return inspect(v)
}
func dc_macos_data_vault_save(_ v:inout dc_macos_vault,_ g:String,_ key:TextKey,_ value:TextKey)->Int32 {
  precondition(g==fixtureGroup)
  return inspect(v)
}
func dc_macos_vault_delete_migrated(_ v:inout dc_macos_vault,_ g:String?,_ ref:String)->Int32 {
  precondition(g==fixtureGroup)
  return inspect(v)
}
func dc_macos_data_vault_import(_ old:inout dc_macos_vault,_ dest:inout dc_macos_vault,
                                _ group:UnsafePointer<CChar>,_ ref:String)->Int32 {
  precondition(old.allow_interaction==1 && old.authentication_context==nil && String(cString:group)==fixtureGroup)
  precondition(inspect(dest)==1 && String(cString:old.service)==String(cString:dest.service))
  migrations.append(ref)
  dest.status=0
  return 1
}
func exerciseAccount(_ label:String) {
  var value:UnsafeMutablePointer<CChar>?
  let r=account.load(account.user,"slot",&value)
  free(value)
  let w=account.save(account.user,"slot","test")
  let d=account.save(account.user,"slot",nil)
  check(r==1 && w==1 && d==1 && interactive.isEmpty && migrations.isEmpty,label)
  interactive.removeAll()
}
let url=URL(fileURLWithPath:"/fixture")
check(saveCredential("slot","test") && writes==["slot"] && interactive.isEmpty,"default credential write is silent")
check(deleteProviderCredential("slot") && interactive.isEmpty,"default deletion silent")
interactive.removeAll()
_ = openDeepSeekAccount(url)
exerciseAccount("DeepSeek login, refresh, logout noninteractive")
for kind in ["kimi","chatgpt"] {
  _ = openPlanAccount(url,kind:kind)
  exerciseAccount(kind+" login, refresh, logout noninteractive")
}
func onlyRead(_ label:String) {
  let before=writes
  var raw:UnsafeMutablePointer<CChar>?
  let result=account.load(account.user,"slot",&raw)
  free(raw)
  check(result==1 && account.save(account.user,"slot","new")==0 && account.save(account.user,"slot",nil)==0
    && writes==before && migrations.isEmpty && interactive.isEmpty,label+" read-only query cannot change credentials")
}
_ = openDeepSeekAccount(url,access:.readOnly)
onlyRead("DeepSeek")
_ = openPlanAccount(url,kind:"kimi",access:.readOnly)
onlyRead("plan")
_ = openPlanAccount(url,kind:"kimi",access:.renew)
check(account.save(account.user,"slot","renewed")==1 && account.save(account.user,"slot",nil)==0
      && account.save(account.user,"slot","")==0 && items["slot"]=="renewed" && interactive.isEmpty,
      "silent renewal can only write a nonempty replacement")
_ = openDeepSeekAccount(url,access:.discardRejected)
let callbacks=domains.count
check(account.save(account.user,"slot","new")==0 && account.save(account.user,"slot",nil)==1
      && items["slot"]==nil && domains.count==callbacks && migrations.isEmpty && interactive.isEmpty,
      "rejected token cleanup uses only current slot and cannot import or erase legacy")
for service in ["mcp","web-search"] {
  if service=="mcp" { configureMCPVault(testHandle) } else { configureWebSearchVault(testHandle) }
  var raw:UnsafeMutablePointer<CChar>?
  domains.removeAll()
  let r=network.load(nil,"dir","key",&raw)
  let w=network.save(nil,"dir","key","test")
  let d=network.save(nil,"dir","key",nil)
  check(r==1 && w==1 && d==1 && domains==Array(repeating:"org.dunlin.desktop."+service,count:3)
        && interactive.isEmpty && migrations.isEmpty,service+" silent load, write and cleanup with exact namespace")
  interactive.removeAll()
}
let prior=reads.count
entitled=false
let saved=saveCredential("slot","new")
check(!saved && !canMigrateCredentialForCommand() && migrations.isEmpty && reads.count==prior,
      "missing group never migrates or overwrites")
// 仅在共享库中清理，失败或无法读回不能报告成功，不能顺带删除另一项。
let retired="ck"+String(repeating:"1",count:32)
items[retired]="old"
let writesBefore=writes
check(!retireCommandCredential(retired) && items[retired]=="old" && writes==writesBefore,
      "rotation cannot fall back to a private group")
entitled=true
items["current"]="new"
writeStatus=errSecInteractionNotAllowed
check(!retireCommandCredential(retired) && items[retired]=="old" && interactive.isEmpty,
      "rotation denied without prompt or loss of the current key")
writeStatus=errSecSuccess
readStatus=errSecInteractionNotAllowed
check(!retireCommandCredential(retired) && items[retired]==nil && items["current"]=="new",
      "unconfirmed retirement cannot claim success")
readStatus=errSecSuccess
items[retired]="old"
check(retireCommandCredential(retired) && items[retired]==nil && items["current"]=="new"
      && migrations.isEmpty && interactive.isEmpty, "silent retirement reads back only the obsolete shared item")
check(migrateCredentialForCommand("manually-confirmed")==0 && migrations==["manually-confirmed"],
      "explicit migration authorizes only the source")
check(migrateModelCredential("")==errSecParam && migrations.count==1,"invalid migration target rejected")
let loginImport = DeepSeekLoginImport()
_ = openDeepSeekAccount(url,access:.confirmedImport(loginImport))
var out:UnsafeMutablePointer<CChar>?
check(account.load(account.user,"confirmed-login",&out)==1 && migrations==["manually-confirmed","confirmed-login"]
      && account.save(account.user,"slot",nil)==0 && interactive.isEmpty,"confirmed login migration gets no general write access")
free(out)
out = nil
check(account.load(account.user,"different-login",&out)==0 && out==nil && loginImport.issue==nil
      && migrations==["manually-confirmed","confirmed-login"],"one confirmation cannot import a second login")
let before=(reads.count,writes.count)
_ = readCredential("slot",allowInteraction:true)
_ = writeCredential("slot","blocked",allowInteraction:true)
check(!deleteProviderCredential("slot",allowInteraction:true) && before==(reads.count,writes.count)
      && interactive.isEmpty && migrations.count==2,"stale interactive requests cannot enter the vault")
exit(failures==0 ? 0 : 1)
