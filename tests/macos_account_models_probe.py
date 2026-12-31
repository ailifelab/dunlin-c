#!/usr/bin/env python3
"""Build the production account panel with only its native I/O factory replaced.
The existing trusted C vault/HTTP test seam uses an owned token and no network.
Not real sign-in, user Keychain or real-model evidence.
"""
import pathlib,subprocess,sys,shutil,json,hashlib,plistlib
root=pathlib.Path.cwd();out=pathlib.Path(sys.argv[1]).resolve();assert out.is_relative_to(root/'build');out.mkdir(parents=True,exist_ok=True)
folder=root/'dunlin-copilot/macos/Sources/DunlinApp';source=(folder/'Providers/DeepSeekAccountView.swift').read_text();a=source.index('func openDeepSeekAccount(');b=source.index('func rejectDeepSeekCredential(',a)
factory=r'''
func openDeepSeekAccount(_ directory:URL, access _:DeepSeekVaultAccess = .account)->OpaquePointer? {
 var vault=dc_deepseek_vault(user:nil,load:{_,_,value in value?.pointee=strdup("OWNED_PANEL_FIXTURE");return 1},save:{_,_,_ in return 1})
 var http=dc_deepseek_http(user:nil,request:{_,_,url,token,_,status in
   precondition(url.map {String(cString:$0)} == "https://api.deepseek.com/models")
   precondition(token.map {String(cString:$0)} == "OWNED_PANEL_FIXTURE")
   status?.pointee=200
   return strdup("{\"data\":[{\"id\":\"deepseek-flash\",\"name\":\"Flash 夹具\",\"context_window\":8192,\"max_output_tokens\":512},{\"id\":\"deepseek-v4-pro\",\"name\":\"Pro 夹具\",\"context_window\":8192,\"max_output_tokens\":512},{\"id\":\"unknown-new\",\"name\":\"尚不兼容的夹具模型\"}]}")
 })
 return dc_deepseek_account_open(directory.path,&vault,&http)
}
'''
(out/'DeepSeekAccountView.swift').write_text(source[:a]+factory+source[b:])
(out/'ProbeApp.swift').write_text('''import SwiftUI
import CDesktop
@main struct AccountPanelProbe:App {
 @StateObject private var store=WorkspaceStore()
 var body:some Scene {
  WindowGroup {
   DeepSeekAccountPanel(account:store.authorizationSessions().deepSeek, onSaved: { _ in })
    .id(store.directory.path).environmentObject(store).padding(24).frame(width:700)
  }
 }
}
''')
sources=[p for p in folder.rglob('*.swift') if p.name not in ['App.swift','DeepSeekAccountView.swift']]+[out/'DeepSeekAccountView.swift',out/'ProbeApp.swift']
inputs=[dict(path=str(p.relative_to(root)),sha256=hashlib.sha256(p.read_bytes()).hexdigest()) for p in sources if p.is_relative_to(root)]
(out/'inputs.json').write_text(json.dumps(dict(files=inputs,limits='Only openDeepSeekAccount factory replaced in test copy, using existing C trusted vault/HTTP seam. Other account/store/UI/save code unchanged. No real account/credential/network claim.'),indent=2)+'\n')
exe=out/'DunlinApp';core=root/'build/desktop/xcode-Debug';deps=root/'build/native-deps/macos26';media=root/'build/native-deps/media-current'
cmd=['xcrun','swiftc','-swift-version','5','-target','arm64-apple-macos26.0',
     '-whole-module-optimization','-num-threads','4',
     '-Xcc','-Iinclude','-Xcc','-Ibuild/native-deps/macos26/include',
     '-I',str(root/'dunlin-copilot/macos/Sources/CDesktop'),'-L',str(core),*map(str,sources),
     '-ldunlin-desktop','-ldunlin','-ldunlin-kernel',
     str(media/'lib/libcurl.a'),str(deps/'lib/libssl.a'),str(deps/'lib/libcrypto.a'),str(deps/'lib/libjson-c.a'),
     '-lsqlite3','-lxml2','-liconv','-lz','-framework','AppKit','-framework','SwiftUI','-framework','Security',
     '-framework','SystemConfiguration','-framework','CoreFoundation','-framework','CoreServices',
     '-framework','ImageIO','-framework','CoreGraphics','-o',str(exe)]
subprocess.run(cmd,check=True)
app=out/'Dunlin Account Review.app';(app/'Contents/MacOS').mkdir(parents=True,exist_ok=True);shutil.copy2(exe,app/'Contents/MacOS/DunlinApp')
info=dict(CFBundleIdentifier='org.dunlin.desktop.account-ui-fixture',CFBundleName='Dunlin Account Review',CFBundleDisplayName='Dunlin Account Review',CFBundleExecutable='DunlinApp',CFBundlePackageType='APPL',CFBundleVersion='4',CFBundleShortVersionString='0.3.1',LSMinimumSystemVersion='26.0',NSHighResolutionCapable=True)
(app/'Contents/Info.plist').write_bytes(plistlib.dumps(info));subprocess.run(['codesign','--force','--sign','-',str(app)],check=True)
print('PASS built production account panel with isolated C account I/O fixture only')
