"""只带入被测生产代码，系统交互在编译前替换为私有类型。"""
import sys
from pathlib import Path
root=Path('dunlin-copilot/macos/Sources/DunlinApp')
def part(file,a,b=None):
    text=(root/(file+'.swift')).read_text()
    start=text.index(a)
    return text[start:text.index(b,start) if b else None]
template=(Path(__file__).parent/(sys.argv[2]+'.swift')).read_text()
if sys.argv[2]=='Vault':
    c='Platform/CredentialAndCallbacks'
    fixture=Path('tests/macos_credential_lifecycle.swift').read_text()
    functions=part(c,'enum ModelCredentialError:', 'func withAgentModelVault')+part(c,'private func readModelVaultItem','func modelCredential(')+part(c,'func writeCredential(', 'func migrateCredentialForCommand')
    template=template.replace('// VAULT',fixture[:fixture.index('let directory =')]+functions)
elif sys.argv[2]=='Capture':
    a='Chat/AttachmentStore'
    capture=part('Platform/ScreenshotCapture','@MainActor final class ScreenshotCapture','        guard let image =')
    template=template.replace('// CAPTURE',capture+'        fatalError("禁止进入成功截图分支")\n      }\n    }\n  }\n}\n')
    template=template.replace('// ATTACH',part(a,'  var attachmentInteraction:', '  var canOrganizeDraftAttachments:')+part(a,'  func resetAttachments()', '  func reloadPendingAttachment')+part(a,'  func captureScreenshot()', '  func attachmentMessage('))
elif sys.argv[2]=='System':
    i='Platform/IdentityStore'
    template=template.replace('// ADMIN',part(i,'private final class GuestBiometricResult','extension DesktopIdentity'))
    template=template.replace('// LEAVE',part(i,'  func leaveGuest()', '  private func finishLeavingGuest()'))
    template=template.replace('// NOTIFY',part('Settings/GeneralSettingsView','  func refreshNotificationStatus()', '  func notifyCompletion('))
    mock=Path('tests/macos_chat_settings.py').read_text()
    template=template.replace('// CENTER',mock[mock.index('final class UNUserNotificationCenter'):mock.index('@MainActor final class WorkspaceStore')])
else:
    raise ValueError(sys.argv[2])
assert not any(s in template for s in ('import AppKit','import ScreenCaptureKit','import LocalAuthentication','import UserNotifications','import AVFoundation','NSPasteboard','SecItemCopyMatching'))
(Path(sys.argv[1])/'Test.swift').write_text(template)
