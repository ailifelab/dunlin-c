#!/usr/bin/env python3
"""Compile exact production AppKit/Keychain routines into owned native probes.
The ui mode checks constructed approval panels without showing any windows or
accessing credentials. Other modes take an owned synthetic account ID. Only
explicit seed, authorize and delete actions can ask the OS to interact.
Signing and launch are caller-owned.
"""
import argparse,hashlib,json,pathlib,subprocess,tempfile
p=argparse.ArgumentParser();p.add_argument('output',type=pathlib.Path);a=p.parse_args()
root=pathlib.Path(__file__).resolve().parents[1];out=a.output.resolve()
assert any(out != parent and out.is_relative_to(parent)
           for parent in (root/'build', pathlib.Path(tempfile.gettempdir()).resolve()))
out.mkdir(parents=True,exist_ok=True)
credentials=root/'dunlin-copilot/macos/Sources/DunlinApp/Platform/CredentialAndCallbacks.swift';workspace=root/'dunlin-copilot/macos/Sources/DunlinApp/Workspace/WorkspaceStore.swift'
session=credentials.with_name('LegacyModelVaultSession.swift')
c=credentials.read_text();w=workspace.read_text()
code='import AppKit\nimport Security\nimport LocalAuthentication\n'+c[c.index('enum ModelCredentialError:'):c.index('func withAgentModelVault')]
code+=c[c.index('private func readModelVaultItem('):c.index('// An explicit authorization retry')]
code+=c[c.index('func writeCredential('):c.index('func deleteProviderCredential(')]
panel=root/'dunlin-copilot/macos/Sources/DunlinApp/Agent/ToolApprovalPanel.swift'
renderer=panel.with_name('ApprovalArgumentsView.swift')
# 保留原有审批面板与钥匙串断言，补齐生产面板引入的审计类型和模块。
models=panel.parents[1]/'Providers/Models.swift'
module=panel.parents[2]/'CDesktop'
declarations=models.read_text()
code+=declarations[declarations.index('struct ToolApprovalAudit:'):declarations.index('struct StoredGrant:')]
approval=w[w.index('  private func toolReviewAlert('):w.index('  func renameChat(')]
code+='\n'+panel.read_text()+'\n@MainActor final class ApprovalProbe {\n'+approval.replace('  private func toolReviewAlert(', '  func toolReviewAlert(', 1)+'}\n'
code+=r'''
@MainActor func labels(_ view:NSView)->[String] {
 var result:[String]=[]
 if let field=view as? NSTextField { result.append(field.stringValue) }
 if let text=view as? NSTextView { result.append(text.string) }
 for child in view.subviews { result+=labels(child) };return result
}
MainActor.assumeIsolated {
let args=CommandLine.arguments
if args[1]=="ui" {
 let _=NSApplication.shared;let probe=ApprovalProbe()
 for (tool,arguments) in [("mcp__owned__status","{}"),("mcp__owned__command","{\"command\":\"echo fixture\"}"),("ext_owned","{\"x\":1}"),
                          ("mcp__owned__nested",#"{"text":"中文\\n\"quoted\"","nested":{"enabled":true,"items":[1,null,"a/b"]}}"#)] {
  let alert=probe.toolReviewAlert(tool,arguments,workspace:"/isolated-test-workspace",review:nil);let text=labels(alert.accessoryView!)
  precondition(alert.messageText=="允许调用这个外部工具？")
  precondition(text.contains(tool)&&text.contains("调用参数"))
  let expectedObject=try! JSONSerialization.jsonObject(with:Data(arguments.utf8))
  let expected=try! JSONSerialization.data(withJSONObject:expectedObject,options:[.sortedKeys])
  let displayed=text.compactMap { value -> Data? in
   guard let object=(try? JSONSerialization.jsonObject(with:Data(value.utf8))) as? [String:Any] else { return nil }
   return try? JSONSerialization.data(withJSONObject:object,options:[.sortedKeys])
  }
  precondition(displayed.contains(expected))
  precondition(!text.contains("命令"))
  precondition(text.contains("无参数（空 JSON 对象）")==((arguments=="{}")))
  precondition(alert.buttons.count==2&&alert.window.defaultButtonCell==nil)
  precondition(alert.buttons[0].keyEquivalent.isEmpty)
  precondition(alert.buttons[0].title=="仅允许这一次" && alert.buttons[1].title=="拒绝")
  precondition(alert.buttons[1].keyEquivalent=="\u{1b}")
  precondition(alert.buttons[0].accessibilityIdentifier()=="approval.allowOnce")
  precondition(alert.buttons[1].accessibilityIdentifier()=="approval.deny")
  precondition(!alert.window.isVisible)
 }
 print("PASS actual native approval panel full tool name, explicit empty-object label, semantic JSON, per-call buttons and no default allow")
} else {
 let id=args[2];precondition(id.hasPrefix("dunlin-validation-"))
 let fixture="owned-keychain-validation-fixture"
 if args[1]=="seed" {precondition(saveCredential(id,fixture))}
 if args[1]=="authorize" {precondition(try! readCredential(id, allowInteraction: true).get()==fixture)}
 if args[1]=="delete" {
  precondition(saveCredential(id,""))
  precondition(try! readCredential(id).get()==nil)
  precondition(saveCredential(id,""))
  print("PASS production exact credential deletion and absent-item idempotence");exit(0)
 }
 for _ in 0..<8 {
  guard case .success(let value)=readCredential(id), value==fixture else {
   print("UNVERIFIED silent credential unavailable in this process");exit(12)
  }
 }
 print("PASS eight repeated silent production credential reads; fixture only")
}
}
'''
vault=root/'modules/native_vault_macos/vault.c'
vault_header=root/'include/dunlin/native_vault_macos.h'
desktop=root/'desktop/desktop.c'
desktop_header=root/'include/dunlin/desktop.h'
bridge=out/'vault.h'
bridge.write_text('#include "dunlin/native_vault_macos.h"\n#include "dunlin/desktop.h"\n')
deallocator=out/'dc_free.c'
desktop_source=desktop.read_text();free_start=desktop_source.index('void dc_free(void *p)')
deallocator.write_text('#include <stdlib.h>\n'+desktop_source[free_start:desktop_source.index('\n}',free_start)+2]+'\n')
objects=[]
for implementation in (vault,deallocator):
 object_path=out/(implementation.stem+'.o')
 subprocess.run(['xcrun','clang','-std=c11','-Wall','-Wextra','-Werror','-I',str(root/'include'),'-c',str(implementation),'-o',str(object_path)],check=True)
 objects.append(str(object_path))
inputs=[dict(path=str(x.resolve().relative_to(root)),sha256=hashlib.sha256(x.read_bytes()).hexdigest()) for x in [credentials,session,workspace,panel,renderer,models,module/'module.modulemap',vault,vault_header,desktop,desktop_header,pathlib.Path(__file__)]]
for revision in ['A','B']:
 source=out/'main.swift';source.write_text(code+'\nprint("probe build '+revision+'")\n')
 subprocess.run(['xcrun','swiftc','-swift-version','5','-O','-framework','AppKit','-framework','Security',
                 '-I',str(module),'-Xlinker','-dead_strip','-Xcc','-I'+str(root/'include'),'-import-objc-header',str(bridge),
                 str(source),str(session),str(renderer),*objects,'-o',str(out/('probe'+revision))],check=True)
(out/'inputs.json').write_text(json.dumps(dict(inputs=inputs,limits='Exact production functions in native probe, owned fixture account only. Does not migrate historical Keychain ACL or establish locked-keychain behavior.'),indent=2)+'\n')
